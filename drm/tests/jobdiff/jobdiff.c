/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Andrew Haines */

/*
 * jobdiff: compare two GPU job dumps word by word, with our field names.
 *
 *   jobdiff [-a] A.jd B.jd
 *
 * A dump is what jobdump.c (kept beside this file) writes on submit: each job's
 * command head, its extensions and its TA kick heads as words, and every buffer
 * the job points at. jobdiff parses both dumps into those sections, pairs them by
 * role rather than by address -- the command with the command, extension N with
 * extension N, kick N with kick N, and each buffer with the one reached through
 * the same word of the same parent -- then prints every word that differs.
 *
 * A word that is a GPU address inside a dumped buffer is compared by the offset
 * it points at, so the same job run with the buffers elsewhere reports nothing.
 * -a compares the raw words instead, which is what one wants when the addresses
 * are themselves the thing under test.
 *
 * The words' names come from docs/uapi/powervr_sgx_drm.h and from
 * mesa/src/gallium/winsys/sgx/drm/sgx544_words.h, spelled out in the tables below.
 * A word the tables do not define prints as its index alone.
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- limits: nothing here grows without a bound -------------------------- */

/* Longest line a dump may carry. The dumper's own lines are far shorter. */
#define JD_LINE_MAX_BYTES	4096u
/* Words on one line of a dump. The dumper writes eight. */
#define JD_LINE_WORDS		8u
/* Words one section may hold. The uapi's commands are 6, 14 or 20 words. */
#define JD_SECTION_WORDS_MAX	1024u
/* Sections one dump may hold: one command, 16 extensions, a few kicks, buffers. */
#define JD_SECTIONS_MAX		256u
/* Lines one buffer may hold. A 0x10000-byte dump is 2048 eight-word lines. */
#define JD_BO_LINES_MAX		2048u
/* Lines across every buffer of one dump, so a big dump stays bounded. */
#define JD_BO_LINES_TOTAL_MAX	16384u

/* ---- the dump's grammar -------------------------------------------------- */

/* Every line the dumper writes starts with "jd ". */
#define JD_TAG_PREFIX		"jd "
#define JD_TAG_PREFIX_LEN	(sizeof JD_TAG_PREFIX - 1u)
/* A buffer the current dumper writes: "jd bo <va> +<size>". */
#define JD_BO_TAG		"bo"
/* A buffer an older dump writes: "jd @<va>", with no size. */
#define JD_BO_AT		'@'
/* The sections of words: "jd cmd:", "jd kick:", "jd ext <n>". */
#define JD_CMD_TAG		"cmd"
#define JD_KICK_TAG		"kick"
#define JD_EXT_TAG		"ext"
/* The job line before each job's sections; it carries no words to compare. */
#define JD_JOB_TAG		"job"
/*
 * Lines the dumper writes that this tool does not compare. "patch" is a note
 * that a word was changed before the submit; "ioctl" is the arguments of a
 * create ioctl, which is not part of a job. Neither pairs with anything, so
 * both are read and passed over rather than taken for words of the section
 * open at the time, which would fold them into it.
 */
#define JD_PATCH_TAG		"patch"
#define JD_IOCTL_TAG		"ioctl"
/* The words of an uploaded code buffer, which is a buffer like any other. */
#define JD_CODE_TAG		"code"
/* The size the dumper caps a buffer's dump at, when the dump has no size. */
#define JD_BO_DUMP_BYTES_MAX	0x10000u
/* What a word prints as when only one dump has it. */
#define JD_ABSENT		"(absent)"
/* Words print as eight hex places; offsets as "bo<k>+0x<off>". */
#define JD_WORD_FMT		"%08x"
#define JD_ADDR_FMT		"bo%u+0x%x"
#define JD_HEX_DIGITS		16u
#define JD_BYTES_PER_WORD	4u

/* ---- the uapi's commands ------------------------------------------------ */

/*
 * The commands of docs/uapi/powervr_sgx_drm.h. All share the head below; the
 * dumper prints a command's own size as word 0, and no two of these structs are
 * the same size, so word 0 says which one the words are.
 */
#define JD_CMD_SIZE_RENDER	0x50u	/* drm_powervr_sgx_cmd_render, 20 words */
#define JD_CMD_SIZE_TA_KICK	0x18u	/* drm_powervr_sgx_cmd_ta_kick, 6 words */
#define JD_CMD_SIZE_TRANSFER	0x38u	/* drm_powervr_sgx_cmd_transfer, 14 words */

/* The head every command and kick starts with. */
#define JD_HEAD_SIZE_WORD	0u
#define JD_HEAD_PADDING_WORD	1u
#define JD_HEAD_EXTENSIONS_WORD	2u
#define JD_HEAD_WORDS		(JD_HEAD_EXTENSIONS_WORD + 2u)

/* drm_powervr_sgx_cmd_render. */
#define JD_RENDER_DEPTH_ADDR_WORD	4u
#define JD_RENDER_STENCIL_ADDR_WORD	6u
#define JD_RENDER_PE_PDS_ADDR_WORD	8u
#define JD_RENDER_BG_PDS_SECONDARY_WORD	10u
#define JD_RENDER_BG_PDS_PRIMARY_WORD	12u
#define JD_RENDER_PE_PDS_ROWS_WORD	14u
#define JD_RENDER_BG_PDS_SECONDARY_ROWS_WORD 15u
#define JD_RENDER_BG_PDS_PRIMARY_ROWS_WORD	16u
#define JD_RENDER_BG_DEPTH_F32_WORD	17u
#define JD_RENDER_DEPTH_BIAS_UNITS_WORD	18u
#define JD_RENDER_DEPTH_BIAS_FACTOR_WORD	19u

/* drm_powervr_sgx_cmd_ta_kick. */
#define JD_TA_KICK_VDM_BASE_WORD	4u

/* drm_powervr_sgx_cmd_transfer. */
#define JD_TRANSFER_BG_BLOCK_ADDR_WORD	4u
#define JD_TRANSFER_PE_PDS_ADDR_WORD	6u
#define JD_TRANSFER_PE_PDS_ROWS_WORD	8u
#define JD_TRANSFER_FIRST_TILE_X_WORD	9u
#define JD_TRANSFER_FIRST_TILE_Y_WORD	10u
#define JD_TRANSFER_LAST_TILE_X_WORD	11u
#define JD_TRANSFER_LAST_TILE_Y_WORD	12u
#define JD_TRANSFER_BG_DEPTH_F32_WORD	13u

/* ---- the uapi's extensions ----------------------------------------------- */

/* The base every extension starts with: the name, the padding, the next chain. */
#define JD_EXT_NAME_WORD	0u
#define JD_EXT_PADDING_WORD	1u
#define JD_EXT_NEXT_WORD	2u
#define JD_EXT_BASE_WORDS	(JD_EXT_NEXT_WORD + 2u)
/* The names the uapi gives them. */
#define JD_EXT_SGX545_RENDER		1u
#define JD_EXT_SGX545_TA_KICK		2u
#define JD_EXT_SGX530_TRANSFER		3u
#define JD_EXT_VIS_RESULTS		4u
#define JD_EXT_SGX530_ZLS			5u
#define JD_EXT_SGX544_TRANSFER_REGIONS	6u
#define JD_EXT_SGX544_TA			7u
#define JD_EXT_SGX544_RENDER		8u
/* The words the dumper prints of an extension. */
#define JD_EXT_DUMPED_WORDS		10u

/* drm_powervr_sgx_ext_sgx545_render. */
#define JD_E545R_ZLS_CONTROL_WORD	4u
#define JD_E545R_FLAGS_3D_WORD		5u
/* drm_powervr_sgx_ext_sgx545_ta_kick. */
#define JD_E545K_TA_FLAGS2_WORD		4u
#define JD_E545K_PADDING_14_WORD	5u
/* drm_powervr_sgx_ext_sgx530_transfer and drm_powervr_sgx_ext_sgx544_transfer_regions. */
#define JD_E530T_FLAGS_WORD		4u
#define JD_E530T_PADDING_14_WORD	5u
#define JD_E530T_REGION_HEADERS_WORD	6u
/* drm_powervr_sgx_ext_vis_results. */
#define JD_EVIS_RESULTS_HANDLE_WORD	4u
#define JD_EVIS_RESULTS_OFFSET_WORD	5u
/* drm_powervr_sgx_ext_sgx530_zls. */
#define JD_E530Z_FLAGS_WORD		4u
#define JD_E530Z_PADDING_14_WORD	5u
#define JD_E530Z_DEPTH_ADDR_WORD	6u
#define JD_E530Z_STENCIL_ADDR_WORD	8u
/* drm_powervr_sgx_ext_sgx544_ta. */
#define JD_E544T_FLAGS_WORD		4u
#define JD_E544T_PADDING_14_WORD	5u
#define JD_E544T_VDM_ADDR_WORD		6u
#define JD_E544T_WIDTH_WORD		8u
#define JD_E544T_HEIGHT_WORD		9u
/* drm_powervr_sgx_ext_sgx544_render. */
#define JD_E544R_FLAGS_WORD		4u
#define JD_E544R_CORE_STRIDE_WORD	5u
#define JD_E544R_BG_BLOCK_ADDR_WORD	6u
#define JD_E544R_REGION_HEADERS_WORD	8u
/* The uapi's name of the field a buffer's role runs through, when we know it. */
#define JD_FIELD_BG_BLOCK_ADDR		"bg_block_addr"

/* ---- the background block's words --------------------------------------- */

/*
 * From mesa/src/gallium/winsys/sgx/drm/sgx544_words.h: the secondary PDS
 * program, the pixel control word, the primary PDS program, and the words a
 * run carries. These name the words only of the buffer a job reaches through a
 * field called the background block; no other buffer's words are named.
 */
#define JD_BG_WORDS_MAX		24u
#define JD_BG_SECONDARY_WORD	0u
#define JD_BG_PCTL_WORD		1u
#define JD_BG_PRIMARY_WORD	2u
#define JD_BG_ONE_A_WORD	5u	/* 1.0f */
#define JD_BG_ONE_B_WORD	8u	/* 1.0f */
#define JD_BG_W10_WORD		10u
#define JD_BG_W15_WORD		15u
#define JD_BG_W16_WORD		16u
#define JD_BG_W21_WORD		21u

/* ---- a dump's sections -------------------------------------------------- */

enum jd_kind {
	JD_KIND_CMD,
	JD_KIND_EXT,
	JD_KIND_KICK,
	JD_KIND_BO,
	JD_KINDS
};

/* One line of a buffer: JD_LINE_WORDS words, starting at a word index. */
struct jd_line {
	uint32_t first;		/* the word index the line starts at */
	unsigned n;		/* words on it; the last line may be short */
	uint32_t w[JD_LINE_WORDS];
};

/* A dumped buffer. Its lines are held sparsely: an all-zero line is skipped. */
struct jd_bo {
	uint32_t va;		/* the buffer's device address */
	uint32_t bytes;		/* its size, 0 where the dump did not say */
	unsigned lines;
	struct jd_line *at;
};

/*
 * One section: a command, an extension, a kick, or a buffer. role_* say what
 * reached it first, which is how the two dumps pair up.
 */
struct jd_sec {
	enum jd_kind kind;
	unsigned id;		/* an extension's name, or a kick's order */
	unsigned no;		/* its number among the buffers */
	unsigned words;
	uint32_t *w;
	struct jd_bo bo;	/* JD_KIND_BO only */
	enum jd_kind role_kind;
	unsigned role_id;
	unsigned role_word;
	bool has_role;
};

struct jd_dump {
	const char *path;
	struct jd_sec sec[JD_SECTIONS_MAX];
	unsigned nsec;
	unsigned nobo;
};

/* ---- the field-name tables ---------------------------------------------- */

struct jd_name {
	unsigned word;
	const char *name;
};

#define JD_TABLE_N(t)	(sizeof(t) / sizeof((t)[0]))

/* The head, which every command and kick shares. */
static const struct jd_name jd_head_fields[] = {
	{ JD_HEAD_SIZE_WORD, "size" },
	{ JD_HEAD_PADDING_WORD, "_padding_4" },
	{ JD_HEAD_EXTENSIONS_WORD, "extensions" },
	{ JD_HEAD_EXTENSIONS_WORD + 1u, "extensions_hi" },
};

/* The extension base. */
static const struct jd_name jd_ext_base_fields[] = {
	{ JD_EXT_NAME_WORD, "name" },
	{ JD_EXT_PADDING_WORD, "_padding_4" },
	{ JD_EXT_NEXT_WORD, "next" },
	{ JD_EXT_NEXT_WORD + 1u, "next_hi" },
};

static const struct jd_name jd_ext_sgx545_render[] = {
	{ JD_E545R_ZLS_CONTROL_WORD, "zls_control" },
	{ JD_E545R_FLAGS_3D_WORD, "flags_3d" },
};

static const struct jd_name jd_ext_sgx545_ta_kick[] = {
	{ JD_E545K_TA_FLAGS2_WORD, "ta_flags2" },
	{ JD_E545K_PADDING_14_WORD, "_padding_14" },
};

static const struct jd_name jd_ext_sgx530_transfer[] = {
	{ JD_E530T_FLAGS_WORD, "flags" },
	{ JD_E530T_PADDING_14_WORD, "_padding_14" },
	{ JD_E530T_REGION_HEADERS_WORD, "region_headers_addr" },
	{ JD_E530T_REGION_HEADERS_WORD + 1u, "region_headers_addr_hi" },
};

static const struct jd_name jd_ext_vis_results[] = {
	{ JD_EVIS_RESULTS_HANDLE_WORD, "results_handle" },
	{ JD_EVIS_RESULTS_OFFSET_WORD, "results_offset" },
};

static const struct jd_name jd_ext_sgx530_zls[] = {
	{ JD_E530Z_FLAGS_WORD, "flags" },
	{ JD_E530Z_PADDING_14_WORD, "_padding_14" },
	{ JD_E530Z_DEPTH_ADDR_WORD, "depth_addr" },
	{ JD_E530Z_DEPTH_ADDR_WORD + 1u, "depth_addr_hi" },
	{ JD_E530Z_STENCIL_ADDR_WORD, "stencil_addr" },
	{ JD_E530Z_STENCIL_ADDR_WORD + 1u, "stencil_addr_hi" },
};

static const struct jd_name jd_ext_sgx544_transfer_regions[] = {
	{ JD_E530T_FLAGS_WORD, "flags" },
	{ JD_E530T_PADDING_14_WORD, "_padding_14" },
	{ JD_E530T_REGION_HEADERS_WORD, "region_headers_addr" },
	{ JD_E530T_REGION_HEADERS_WORD + 1u, "region_headers_addr_hi" },
};

static const struct jd_name jd_ext_sgx544_ta[] = {
	{ JD_E544T_FLAGS_WORD, "flags" },
	{ JD_E544T_PADDING_14_WORD, "_padding_14" },
	{ JD_E544T_VDM_ADDR_WORD, "vdm_addr" },
	{ JD_E544T_VDM_ADDR_WORD + 1u, "vdm_addr_hi" },
	{ JD_E544T_WIDTH_WORD, "width" },
	{ JD_E544T_HEIGHT_WORD, "height" },
};

static const struct jd_name jd_ext_sgx544_render[] = {
	{ JD_E544R_FLAGS_WORD, "flags" },
	{ JD_E544R_CORE_STRIDE_WORD, "region_headers_core_stride" },
	{ JD_E544R_BG_BLOCK_ADDR_WORD, "bg_block_addr" },
	{ JD_E544R_BG_BLOCK_ADDR_WORD + 1u, "bg_block_addr_hi" },
	{ JD_E544R_REGION_HEADERS_WORD, "region_headers_addr" },
	{ JD_E544R_REGION_HEADERS_WORD + 1u, "region_headers_addr_hi" },
};

static const struct jd_name jd_cmd_render[] = {
	{ JD_RENDER_DEPTH_ADDR_WORD, "depth_addr" },
	{ JD_RENDER_DEPTH_ADDR_WORD + 1u, "depth_addr_hi" },
	{ JD_RENDER_STENCIL_ADDR_WORD, "stencil_addr" },
	{ JD_RENDER_STENCIL_ADDR_WORD + 1u, "stencil_addr_hi" },
	{ JD_RENDER_PE_PDS_ADDR_WORD, "pixel_event_pds_addr" },
	{ JD_RENDER_PE_PDS_ADDR_WORD + 1u, "pixel_event_pds_addr_hi" },
	{ JD_RENDER_BG_PDS_SECONDARY_WORD, "bg_pds_secondary_addr" },
	{ JD_RENDER_BG_PDS_SECONDARY_WORD + 1u, "bg_pds_secondary_addr_hi" },
	{ JD_RENDER_BG_PDS_PRIMARY_WORD, "bg_pds_primary_addr" },
	{ JD_RENDER_BG_PDS_PRIMARY_WORD + 1u, "bg_pds_primary_addr_hi" },
	{ JD_RENDER_PE_PDS_ROWS_WORD, "pixel_event_pds_rows" },
	{ JD_RENDER_BG_PDS_SECONDARY_ROWS_WORD, "bg_pds_secondary_rows" },
	{ JD_RENDER_BG_PDS_PRIMARY_ROWS_WORD, "bg_pds_primary_rows" },
	{ JD_RENDER_BG_DEPTH_F32_WORD, "bg_depth_f32" },
	{ JD_RENDER_DEPTH_BIAS_UNITS_WORD, "depth_bias_units" },
	{ JD_RENDER_DEPTH_BIAS_FACTOR_WORD, "depth_bias_factor_f32" },
};

static const struct jd_name jd_cmd_ta_kick[] = {
	{ JD_TA_KICK_VDM_BASE_WORD, "vdm_base" },
	{ JD_TA_KICK_VDM_BASE_WORD + 1u, "vdm_base_hi" },
};

static const struct jd_name jd_cmd_transfer[] = {
	{ JD_TRANSFER_BG_BLOCK_ADDR_WORD, "bg_block_addr" },
	{ JD_TRANSFER_BG_BLOCK_ADDR_WORD + 1u, "bg_block_addr_hi" },
	{ JD_TRANSFER_PE_PDS_ADDR_WORD, "pixel_event_pds_addr" },
	{ JD_TRANSFER_PE_PDS_ADDR_WORD + 1u, "pixel_event_pds_addr_hi" },
	{ JD_TRANSFER_PE_PDS_ROWS_WORD, "pixel_event_pds_rows" },
	{ JD_TRANSFER_FIRST_TILE_X_WORD, "first_tile_x" },
	{ JD_TRANSFER_FIRST_TILE_Y_WORD, "first_tile_y" },
	{ JD_TRANSFER_LAST_TILE_X_WORD, "last_tile_x" },
	{ JD_TRANSFER_LAST_TILE_Y_WORD, "last_tile_y" },
	{ JD_TRANSFER_BG_DEPTH_F32_WORD, "bg_depth_f32" },
};

static const struct jd_name jd_bg_block[] = {
	{ JD_BG_SECONDARY_WORD, "bg_secondary_pds" },
	{ JD_BG_PCTL_WORD, "bg_pctl" },
	{ JD_BG_PRIMARY_WORD, "bg_primary_pds" },
	{ JD_BG_ONE_A_WORD, "bg_one_a_f32" },
	{ JD_BG_ONE_B_WORD, "bg_one_b_f32" },
	{ JD_BG_W10_WORD, "bg_w10" },
	{ JD_BG_W15_WORD, "bg_w15" },
	{ JD_BG_W16_WORD, "bg_w16" },
	{ JD_BG_W21_WORD, "bg_w21" },
};

/* Look one word up in a name table. NULL when the table has no such word. */
static const char *jd_lookup(const struct jd_name *t, unsigned n, unsigned word)
{
	unsigned i;

	for (i = 0; i < n; i++)
		if (t[i].word == word)
			return t[i].name;
	return NULL;
}

/*
 * The name of one word of a command, extension or kick. A command's words are
 * named by the size it carries as word 0, an extension's by its number. A word
 * the tables do not define has no name and prints as its index alone.
 */
static const char *jd_section_name(const struct jd_sec *s, unsigned w)
{
	const struct jd_name *t;
	unsigned n;

	switch (s->kind) {
	case JD_KIND_EXT:
		t = jd_ext_base_fields;
		n = JD_TABLE_N(jd_ext_base_fields);
		if (w < JD_EXT_BASE_WORDS)
			return jd_lookup(t, n, w);
		switch (s->id) {
		case JD_EXT_SGX545_RENDER:
			t = jd_ext_sgx545_render;
			n = JD_TABLE_N(jd_ext_sgx545_render);
			break;
		case JD_EXT_SGX545_TA_KICK:
			t = jd_ext_sgx545_ta_kick;
			n = JD_TABLE_N(jd_ext_sgx545_ta_kick);
			break;
		case JD_EXT_SGX530_TRANSFER:
			t = jd_ext_sgx530_transfer;
			n = JD_TABLE_N(jd_ext_sgx530_transfer);
			break;
		case JD_EXT_VIS_RESULTS:
			t = jd_ext_vis_results;
			n = JD_TABLE_N(jd_ext_vis_results);
			break;
		case JD_EXT_SGX530_ZLS:
			t = jd_ext_sgx530_zls;
			n = JD_TABLE_N(jd_ext_sgx530_zls);
			break;
		case JD_EXT_SGX544_TRANSFER_REGIONS:
			t = jd_ext_sgx544_transfer_regions;
			n = JD_TABLE_N(jd_ext_sgx544_transfer_regions);
			break;
		case JD_EXT_SGX544_TA:
			t = jd_ext_sgx544_ta;
			n = JD_TABLE_N(jd_ext_sgx544_ta);
			break;
		case JD_EXT_SGX544_RENDER:
			t = jd_ext_sgx544_render;
			n = JD_TABLE_N(jd_ext_sgx544_render);
			break;
		default:
			return NULL;
		}
		return jd_lookup(t, n, w);
	case JD_KIND_CMD:
	case JD_KIND_KICK:
		if (w < JD_HEAD_WORDS) {
			t = jd_head_fields;
			n = JD_TABLE_N(jd_head_fields);
			return jd_lookup(t, n, w);
		}
		if (s->words <= JD_HEAD_SIZE_WORD)
			return NULL;
		switch (s->w[JD_HEAD_SIZE_WORD]) {
		case JD_CMD_SIZE_RENDER:
			t = jd_cmd_render;
			n = JD_TABLE_N(jd_cmd_render);
			break;
		case JD_CMD_SIZE_TA_KICK:
			t = jd_cmd_ta_kick;
			n = JD_TABLE_N(jd_cmd_ta_kick);
			break;
		case JD_CMD_SIZE_TRANSFER:
			t = jd_cmd_transfer;
			n = JD_TABLE_N(jd_cmd_transfer);
			break;
		default:
			return NULL;
		}
		return jd_lookup(t, n, w);
	default:
		return NULL;
	}
}

/*
 * The name of one word of a buffer. Only a buffer reached through a field the
 * uapi calls the background block has words our tables name; every other
 * buffer's words print as their index.
 */
static const char *jd_bo_name(const struct jd_dump *d, unsigned bo, unsigned w);

/* ---- reading a dump ----------------------------------------------------- */

/* The words a line carries, up to cap of them. Their count, or 0. */
static unsigned jd_scan_words(const char *p, unsigned cap, uint32_t *out)
{
	unsigned n = 0;

	while (*p == ' ' || *p == '\t')
		p++;
	while (*p && n + 1 <= cap) {
		char *end;
		unsigned long v;

		errno = 0;
		v = strtoul(p, &end, JD_HEX_DIGITS);
		if (end == p || errno != 0)
			break;
		out[n++] = (uint32_t)v;
		p = end;
		while (*p == ' ' || *p == '\t')
			p++;
	}
	return n;
}

/* Open the next section of a dump. */
static struct jd_sec *jd_open(struct jd_dump *d, enum jd_kind kind, unsigned id)
{
	struct jd_sec *s;

	if (d->nsec >= JD_SECTIONS_MAX) {
		fprintf(stderr, "jobdiff: %s: over %u sections\n", d->path, JD_SECTIONS_MAX);
		exit(EXIT_FAILURE);
	}
	s = &d->sec[d->nsec++];
	memset(s, 0, sizeof *s);
	s->kind = kind;
	s->id = id;
	s->w = calloc(JD_SECTION_WORDS_MAX, sizeof *s->w);
	if (!s->w) {
		fprintf(stderr, "jobdiff: %s: out of memory\n", d->path);
		exit(EXIT_FAILURE);
	}
	if (kind == JD_KIND_BO)
		s->no = d->nobo++;
	return s;
}

/* Append words to a section. */
static void jd_add_words(struct jd_dump *d, struct jd_sec *s, unsigned n, const uint32_t *w)
{
	if (s->words + n > JD_SECTION_WORDS_MAX) {
		fprintf(stderr, "jobdiff: %s: a section is over %u words\n",
			d->path, JD_SECTION_WORDS_MAX);
		exit(EXIT_FAILURE);
	}
	memcpy(s->w + s->words, w, n * sizeof *w);
	s->words += n;
}

/*
 * One line of a buffer. A line the buffer already holds is folded into it, so a
 * buffer the dumper prints twice -- as it does for a buffer a job points at from
 * two sections -- is one buffer here.
 */
static void jd_add_line(struct jd_dump *d, struct jd_sec *s, uint32_t first,
			unsigned n, const uint32_t *w)
{
	struct jd_bo *bo = &s->bo;
	unsigned i, k;

	for (i = 0; i < bo->lines; i++) {
		struct jd_line *l = &bo->at[i];

		if (l->first != first)
			continue;
		for (k = 0; k < n && k < JD_LINE_WORDS; k++)
			l->w[k] = w[k];
		l->n = n < JD_LINE_WORDS ? n : JD_LINE_WORDS;
		return;
	}
	if (bo->lines >= JD_BO_LINES_MAX || d->nobo >= JD_SECTIONS_MAX)
		return;
	bo->at = realloc(bo->at, (bo->lines + 1) * sizeof *bo->at);
	if (!bo->at) {
		fprintf(stderr, "jobdiff: %s: out of memory\n", d->path);
		exit(EXIT_FAILURE);
	}
	memset(&bo->at[bo->lines], 0, sizeof bo->at[bo->lines]);
	bo->at[bo->lines].first = first;
	bo->at[bo->lines].n = n < JD_LINE_WORDS ? n : JD_LINE_WORDS;
	memcpy(bo->at[bo->lines].w, w, (n < JD_LINE_WORDS ? n : JD_LINE_WORDS) * sizeof *w);
	bo->lines++;
}

/*
 * A line's words, whether the line carries its own address ("jd  <addr>: w0 ...",
 * the current dumper) or not (the older dumps, one run of lines from the buffer's
 * own start, all-zero lines and all).
 */
static void jd_bo_lines(struct jd_dump *d, struct jd_sec *s, const char *rest, bool has_addr)
{
	uint32_t w[JD_LINE_WORDS];
	unsigned n;

	n = jd_scan_words(rest, JD_LINE_WORDS, w);
	if (n == 0)
		return;
	if (has_addr) {
		char *end;
		uint32_t addr, off;

		addr = (uint32_t)strtoul(rest, &end, JD_HEX_DIGITS);
		if (end == rest || *end != ':')
			return;
		off = addr - s->bo.va;
		if (off % JD_BYTES_PER_WORD != 0) {
			fprintf(stderr, "jobdiff: %s: a line at %08x is off buffer %08x's start\n",
				d->path, addr, s->bo.va);
			return;
		}
		/* Grow the buffer's size to what the lines reach, when the dump
		 * did not print one. */
		if (s->bo.bytes == 0 || addr + (uint32_t)n * JD_BYTES_PER_WORD >
		    s->bo.va + s->bo.bytes)
			s->bo.bytes = addr + (uint32_t)n * JD_BYTES_PER_WORD - s->bo.va;
		jd_add_line(d, s, off / JD_BYTES_PER_WORD, n, w);
		return;
	}
	jd_add_line(d, s, (uint32_t)s->bo.lines * JD_LINE_WORDS, n, w);
}

/* A dump's size in words: the size word 0 says, or the words read. */
/*
 * How many words of a section to compare. A command and a kick carry their own
 * size as word 0, so that says where they end; an extension carries its name
 * there instead, and the dumper prints a fixed ten words of one, so ten it is.
 */
static unsigned jd_dumped_words(const struct jd_sec *s)
{
	uint32_t size;

	if (s->kind == JD_KIND_EXT)
		return s->words < JD_EXT_DUMPED_WORDS ? s->words : JD_EXT_DUMPED_WORDS;
	if (s->words <= JD_HEAD_SIZE_WORD)
		return s->words;
	size = s->w[JD_HEAD_SIZE_WORD];
	if (size % JD_BYTES_PER_WORD == 0 && size / JD_BYTES_PER_WORD <= JD_SECTION_WORDS_MAX &&
	    size / JD_BYTES_PER_WORD >= s->words)
		return size / JD_BYTES_PER_WORD;
	return s->words;
}

/* Whether a line opens with a tag, and the tag's length. 0 when it does not. */
static unsigned jd_tag_len(const char *rest, const char *tag)
{
	size_t len = strlen(tag);

	if (strncmp(rest, tag, len) != 0)
		return 0;
	if (rest[len] != ' ')
		return 0;
	return (unsigned)len;
}

/* Read one dump. Every line the dumper writes is understood; none is guessed. */
static void jd_read(const char *path, struct jd_dump *d)
{
	FILE *f;
	char line[JD_LINE_MAX_BYTES];
	struct jd_sec *cur = NULL;
	bool cur_is_bo = false;
	/* Whether the buffer being read writes each line's own address. The
	 * current dumper does; the older dumps wrote no address at all. */
	bool bo_has_addr = false;
	unsigned bo_tag_len;

	d->path = path;
	f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "jobdiff: %s: %s\n", path, strerror(errno));
		exit(EXIT_FAILURE);
	}
	while (fgets(line, sizeof line, f)) {
		const char *p = line;
		const char *rest;

		while (*p == ' ' || *p == '\t')
			p++;
		if (strncmp(p, JD_TAG_PREFIX, JD_TAG_PREFIX_LEN) != 0)
			continue;
		p += JD_TAG_PREFIX_LEN;
		while (*p == ' ' || *p == '\t')
			p++;
		rest = p;

		/* "jd bo <va> +<size>" and "jd code <va> +<size>" both open a buffer
		 * of a known size, whose lines carry their own address. */
		bo_tag_len = jd_tag_len(rest, JD_BO_TAG) ? (unsigned)jd_tag_len(rest, JD_BO_TAG)
							     : (unsigned)jd_tag_len(rest,
								JD_CODE_TAG);
		if (bo_tag_len != 0) {
			char *end;
			const char *num = rest + bo_tag_len + 1;

			cur = jd_open(d, JD_KIND_BO, 0);
			cur->bo.va = (uint32_t)strtoul(num, &end, JD_HEX_DIGITS);
			if (end > num && *end == '+')
				cur->bo.bytes = (uint32_t)strtoul(end + 1, NULL, JD_HEX_DIGITS);
			cur_is_bo = true;
			bo_has_addr = true;
			continue;
		}
		/* "jd patch" and "jd ioctl" are read and passed over: neither is part
		 * of a job, and an ioctl's words must not fold into the last one. */
		if (jd_tag_len(rest, JD_PATCH_TAG) != 0 || jd_tag_len(rest, JD_IOCTL_TAG) != 0) {
			cur = NULL;
			cur_is_bo = false;
			bo_has_addr = false;
			continue;
		}
		if (*rest == JD_BO_AT) {
			cur = jd_open(d, JD_KIND_BO, 0);
			cur->bo.va = (uint32_t)strtoul(rest + 1, NULL, JD_HEX_DIGITS);
			cur_is_bo = true;
			bo_has_addr = false;
			continue;
		}
		if (strncmp(rest, JD_CMD_TAG, 3) == 0 && rest[3] == ':') {
			cur = jd_open(d, JD_KIND_CMD, 0);
			cur_is_bo = false;
			bo_has_addr = false;
			continue;
		}
		if (strncmp(rest, JD_KICK_TAG, 4) == 0 && rest[4] == ':') {
			unsigned i, kicks = 0;

			for (i = 0; i < d->nsec; i++)
				if (d->sec[i].kind == JD_KIND_KICK)
					kicks++;
			cur = jd_open(d, JD_KIND_KICK, kicks);
			cur_is_bo = false;
			bo_has_addr = false;
			continue;
		}
		if (strncmp(rest, JD_EXT_TAG, 3) == 0 && rest[3] == ' ') {
			cur = jd_open(d, JD_KIND_EXT,
				      (unsigned)strtoul(rest + 4, NULL, JD_HEX_DIGITS));
			cur_is_bo = false;
			bo_has_addr = false;
			continue;
		}
		if (strncmp(rest, JD_JOB_TAG, 3) == 0 && rest[3] == ' ')
			continue;	/* the job line: its fields carry no words */

		if (!cur)
			continue;
		{
			uint32_t w[JD_LINE_WORDS];
			unsigned n;

			n = jd_scan_words(rest, JD_LINE_WORDS, w);
			if (n == 0)
				continue;
			if (cur_is_bo)
				jd_bo_lines(d, cur, rest, bo_has_addr);
			else
				jd_add_words(d, cur, n, w);
		}
	}
	fclose(f);
}

/* ---- the buffer a word points at ---------------------------------------- */

/*
 * The buffer of a dump that holds a device address, and the word index within it.
 * A hit at the buffer's own address beats a hit inside one, and of several that
 * contain it the smallest wins, so a pointer to a buffer's start is that buffer.
 */
static bool jd_find_bo(const struct jd_dump *d, uint32_t va, unsigned *at, uint32_t *off)
{
	const struct jd_sec *hit = NULL;
	uint32_t hit_bytes = 0;
	unsigned i;

	for (i = 0; i < d->nsec; i++) {
		uint32_t bytes;

		if (d->sec[i].kind != JD_KIND_BO)
			continue;
		bytes = d->sec[i].bo.bytes ? d->sec[i].bo.bytes : JD_BO_DUMP_BYTES_MAX;
		if (va < d->sec[i].bo.va || va >= d->sec[i].bo.va + bytes)
			continue;
		if (va == d->sec[i].bo.va) {
			*at = i;
			*off = 0;
			return true;
		}
		if (!hit || bytes < hit_bytes) {
			hit = &d->sec[i];
			hit_bytes = bytes;
			*at = i;
			*off = va - d->sec[i].bo.va;
		}
	}
	return hit != NULL;
}

/* ---- the roles that pair the dumps up ----------------------------------- */

/* A role: what reached the buffer, in the dump that mentions it. */
struct jd_role {
	enum jd_kind kind;
	unsigned id;
	unsigned word;
};

/* The role of a buffer: the first word of the dump's own sections that holds it.
 * A buffer no word reached takes a role of its own, in the order they appear. */
static void jd_role(struct jd_dump *d)
{
	unsigned i, w, at;
	uint32_t off;

	for (i = 0; i < d->nsec; i++) {
		const struct jd_sec *s = &d->sec[i];

		if (s->kind != JD_KIND_CMD && s->kind != JD_KIND_EXT &&
		    s->kind != JD_KIND_KICK)
			continue;
		for (w = 0; w < s->words; w++) {
			if (!jd_find_bo(d, s->w[w], &at, &off))
				continue;
			if (d->sec[at].has_role)
				break;
			d->sec[at].has_role = true;
			d->sec[at].role_kind = s->kind;
			d->sec[at].role_id = s->id;
			d->sec[at].role_word = w;
			break;
		}
	}
	for (i = 0; i < d->nsec; i++) {
		if (d->sec[i].kind == JD_KIND_BO && !d->sec[i].has_role) {
			d->sec[i].has_role = true;
			d->sec[i].role_kind = JD_KIND_BO;
			d->sec[i].role_id = d->sec[i].no;
			d->sec[i].role_word = 0;
		}
	}
}

/*
 * Pair two dumps' buffers by role, then by order of appearance. pair_a[i] is the
 * buffer of b that goes with a's buffer i, or -1 where b has none.
 */
static void jd_pair(const struct jd_dump *a, const struct jd_dump *b, int *pair_a,
		    unsigned *npair)
{
	unsigned i, k, n = 0;
	bool taken[JD_SECTIONS_MAX];

	memset(taken, 0, sizeof taken);
	for (i = 0; i < a->nsec; i++) {
		pair_a[i] = -1;
		if (a->sec[i].kind != JD_KIND_BO)
			continue;
		for (k = 0; k < b->nsec; k++) {
			if (taken[k] || b->sec[k].kind != JD_KIND_BO)
				continue;
			if (b->sec[k].role_kind != a->sec[i].role_kind ||
			    b->sec[k].role_id != a->sec[i].role_id ||
			    b->sec[k].role_word != a->sec[i].role_word)
				continue;
			pair_a[i] = (int)k;
			taken[k] = true;
			n++;
			break;
		}
	}
	for (i = 0; i < a->nsec; i++) {
		if (pair_a[i] >= 0 || a->sec[i].kind != JD_KIND_BO)
			continue;
		for (k = 0; k < b->nsec; k++) {
			if (taken[k] || b->sec[k].kind != JD_KIND_BO)
				continue;
			pair_a[i] = (int)k;
			taken[k] = true;
			n++;
			break;
		}
	}
	*npair = n;
}

/* ---- printing ----------------------------------------------------------- */

struct jd_cmp {
	const struct jd_dump *a;
	const struct jd_dump *b;
	bool mask;		/* compare GPU addresses by the offset they point at */
};

/* One side's word as it prints: an offset into a dumped buffer, or the raw word. */
static void jd_show(const struct jd_dump *d, bool mask, uint32_t v, char *out, size_t cap)
{
	unsigned at;
	uint32_t off;

	if (mask && jd_find_bo(d, v, &at, &off)) {
		snprintf(out, cap, JD_ADDR_FMT, d->sec[at].no, off);
		return;
	}
	snprintf(out, cap, JD_WORD_FMT, v);
}

/* The name of one word of a buffer, through the field its role runs through. */
static const char *jd_bo_name(const struct jd_dump *d, unsigned bo, unsigned w)
{
	const struct jd_sec *s = &d->sec[bo];
	const struct jd_sec *parent;
	const char *through;
	unsigned i;

	if (s->role_kind != JD_KIND_CMD && s->role_kind != JD_KIND_EXT &&
	    s->role_kind != JD_KIND_KICK)
		return NULL;
	for (i = 0; i < d->nsec; i++) {
		if (d->sec[i].kind == s->role_kind && d->sec[i].id == s->role_id &&
		    d->sec[i].words > s->role_word) {
			parent = &d->sec[i];
			break;
		}
	}
	if (i == d->nsec)
		return NULL;
	through = jd_section_name(parent, s->role_word);
	if (!through || strcmp(through, JD_FIELD_BG_BLOCK_ADDR) != 0)
		return NULL;
	if (w >= JD_BG_WORDS_MAX)
		return NULL;
	return jd_lookup(jd_bg_block, JD_TABLE_N(jd_bg_block), w);
}

/* One section's words as printed, with the label the diff line carries. */
struct jd_label {
	char text[48];
};

/*
 * A section's name as it prints, without the word's own index: the diff lines
 * add that, so "section[index]" reads as, say, ext8[6] for word 6 of extension 8.
 */
static void jd_label_section(const struct jd_sec *s, struct jd_label *l)
{
	switch (s->kind) {
	case JD_KIND_CMD:
		snprintf(l->text, sizeof l->text, "cmd");
		break;
	case JD_KIND_KICK:
		snprintf(l->text, sizeof l->text, "kick%u", s->id);
		break;
	case JD_KIND_EXT:
		snprintf(l->text, sizeof l->text, "ext%u", s->id);
		break;
	default:
		snprintf(l->text, sizeof l->text, "bo%u", s->no);
		break;
	}
}

/*
 * Compare one section's words. A word only one dump has prints as ABSENT rather
 * than as a zero. Returns the words that differ.
 */
static unsigned jd_cmp_words(const struct jd_sec *sa, const struct jd_sec *sb,
			     unsigned words_a, unsigned words_b, const struct jd_cmp *c,
			     struct jd_label *l)
{
	unsigned w, differing = 0;
	char ta[32], tb[32];

	for (w = 0; w < (words_a > words_b ? words_a : words_b); w++) {
		bool have_a = w < words_a, have_b = w < words_b;
		const char *name;

		if (have_a)
			jd_show(c->a, c->mask, sa->w[w], ta, sizeof ta);
		else
			snprintf(ta, sizeof ta, "%s", JD_ABSENT);
		if (have_b)
			jd_show(c->b, c->mask, sb->w[w], tb, sizeof tb);
		else
			snprintf(tb, sizeof tb, "%s", JD_ABSENT);
		if (strcmp(ta, tb) == 0)
			continue;
		name = have_a ? jd_section_name(sa, w) : jd_section_name(sb, w);
		differing++;
		if (name)
			printf("%s[%u] (%s): A=%s B=%s\n", l->text, w, name, ta, tb);
		else
			printf("%s[%u]: A=%s B=%s\n", l->text, w, ta, tb);
	}
	printf("summary: %s %u words differ\n", l->text, differing);
	return differing;
}

/* Compare one pair of buffers over every word index either of them has. */
static unsigned jd_cmp_bo(const struct jd_sec *sa, const struct jd_sec *sb,
			  const struct jd_cmp *c, struct jd_label *l)
{
	unsigned ia = 0, ib = 0, differing = 0;
	char ta[32], tb[32];

	while (ia < sa->bo.lines || ib < sb->bo.lines) {
		struct jd_line *la = ia < sa->bo.lines ? &sa->bo.at[ia] : NULL;
		struct jd_line *lb = ib < sb->bo.lines ? &sb->bo.at[ib] : NULL;
		uint32_t fa = la ? la->first : 0xffffffffu;
		uint32_t fb = lb ? lb->first : 0xffffffffu;
		unsigned k;

		if (fa == fb) {
			for (k = 0; k < la->n; k++) {
				bool have_b = k < lb->n;
				const char *name;

				jd_show(c->a, c->mask, la->w[k], ta, sizeof ta);
				if (have_b)
					jd_show(c->b, c->mask, lb->w[k], tb, sizeof tb);
				else
					snprintf(tb, sizeof tb, "%s", JD_ABSENT);
				if (strcmp(ta, tb) == 0)
					continue;
				name = jd_bo_name(c->a, sa->no, fa + k);
				differing++;
				if (name)
					printf("%s[%u] (%s): A=%s B=%s\n", l->text, fa + k,
					       name, ta, tb);
				else
					printf("%s[%u]: A=%s B=%s\n", l->text, fa + k, ta, tb);
			}
			ia++;
			ib++;
			continue;
		}
		if (fa < fb) {
			for (k = 0; k < la->n; k++) {
				jd_show(c->a, c->mask, la->w[k], ta, sizeof ta);
				differing++;
				printf("%s[%u]: A=%s B=%s\n", l->text, fa + k, ta, JD_ABSENT);
			}
			ia++;
			continue;
		}
		for (k = 0; k < lb->n; k++) {
			jd_show(c->b, c->mask, lb->w[k], tb, sizeof tb);
			differing++;
			printf("%s[%u]: A=%s B=%s\n", l->text, fb + k, JD_ABSENT, tb);
		}
		ib++;
	}
	printf("summary: %s %u words differ\n", l->text, differing);
	return differing;
}

/* Find a section of a dump by its pairing key: the command, a kick's order, or
 * an extension's name. -1 where the dump has none. */
static int jd_find_key(const struct jd_dump *d, enum jd_kind kind, unsigned key)
{
	unsigned i;

	for (i = 0; i < d->nsec; i++) {
		if (d->sec[i].kind != kind)
			continue;
		if (kind == JD_KIND_CMD || d->sec[i].id == key)
			return (int)i;
	}
	return -1;
}

/* The keys of one kind over both dumps, each once, in order of appearance. */
static unsigned jd_keys(const struct jd_dump *a, const struct jd_dump *b,
			enum jd_kind kind, unsigned *keys)
{
	unsigned i, n = 0;

	for (i = 0; i < a->nsec; i++) {
		unsigned key = kind == JD_KIND_CMD ? 0 : a->sec[i].id;
		bool seen = false;
		unsigned k;

		if (a->sec[i].kind != kind)
			continue;
		for (k = 0; k < n; k++)
			if (keys[k] == key) {
				seen = true;
				break;
			}
		if (!seen && n < JD_SECTIONS_MAX)
			keys[n++] = key;
	}
	for (i = 0; i < b->nsec; i++) {
		unsigned key = kind == JD_KIND_CMD ? 0 : b->sec[i].id;
		bool seen = false;
		unsigned k;

		if (b->sec[i].kind != kind)
			continue;
		for (k = 0; k < n; k++)
			if (keys[k] == key) {
				seen = true;
				break;
			}
		if (!seen && n < JD_SECTIONS_MAX)
			keys[n++] = key;
	}
	return n;
}

/* ---- main -------------------------------------------------------------- */

static void jd_usage(void)
{
	fprintf(stderr, "usage: jobdiff [-a] A.jd B.jd\n");
}

int main(int argc, char **argv)
{
	struct jd_cmp c;
	int pair_a[JD_SECTIONS_MAX];
	const char *paths[2];
	struct jd_dump a, b;
	unsigned npair, i, p = 0, differing = 0, unpaired = 0;
	bool mask = true;

	c.mask = mask;
	for (i = 1; i < (unsigned)argc; i++) {
		if (strcmp(argv[i], "-a") == 0) {
			mask = false;
			continue;
		}
		if (p == 2) {
			jd_usage();
			return EXIT_FAILURE;
		}
		paths[p++] = argv[i];
	}
	if (p != 2) {
		jd_usage();
		return EXIT_FAILURE;
	}
	c.mask = mask;
	c.a = &a;
	c.b = &b;

	memset(&a, 0, sizeof a);
	memset(&b, 0, sizeof b);
	jd_read(paths[0], &a);
	jd_read(paths[1], &b);
	jd_role(&a);
	jd_role(&b);
	jd_pair(&a, &b, pair_a, &npair);

	printf("jobdiff: %s and %s, %u buffer pairs, %s raw words\n", paths[0], paths[1],
	       npair, mask ? "masks addresses in" : "compares");

	/* The commands, the kicks and the extensions, in the order a job has them. */
	for (p = 0; p < JD_KINDS - 1u; p++) {
		enum jd_kind kind = (enum jd_kind)p;
		unsigned keys[JD_SECTIONS_MAX], nkey = jd_keys(&a, &b, kind, keys);
		unsigned k;

		for (k = 0; k < nkey; k++) {
			int ia = jd_find_key(&a, kind, keys[k]);
			int ib = jd_find_key(&b, kind, keys[k]);
			const struct jd_sec *sa = ia >= 0 ? &a.sec[ia] : NULL;
			const struct jd_sec *sb = ib >= 0 ? &b.sec[ib] : NULL;
			unsigned words_a = sa ? jd_dumped_words(sa) : 0;
			unsigned words_b = sb ? jd_dumped_words(sb) : 0;
			struct jd_label l;

			jd_label_section(sa ? sa : sb, &l);
			if (!sa)
				printf("%s: only in %s\n", l.text, paths[1]);
			else if (!sb)
				printf("%s: only in %s\n", l.text, paths[0]);
			differing += jd_cmp_words(sa, sb, words_a, words_b, &c, &l);
		}
	}
	/* The buffers, each with the one the other dump reaches the same way. */
	for (i = 0; i < a.nsec; i++) {
		const struct jd_sec *sa = &a.sec[i], *sb;
		struct jd_label l;

		if (sa->kind != JD_KIND_BO)
			continue;
		sb = pair_a[i] >= 0 ? &b.sec[pair_a[i]] : NULL;
		jd_label_section(sa, &l);
		if (!sb) {
			printf("%s: only in %s\n", l.text, paths[0]);
			unpaired++;
			continue;
		}
		differing += jd_cmp_bo(sa, sb, &c, &l);
	}
	/* A buffer only the second dump has has no place above, so say so here. */
	for (i = 0; i < b.nsec; i++) {
		const struct jd_sec *sb = &b.sec[i];
		struct jd_label l;
		unsigned k, paired = 0;

		if (sb->kind != JD_KIND_BO)
			continue;
		for (k = 0; k < a.nsec; k++)
			if (pair_a[(int)k] == (int)i) {
				paired = 1;
				break;
			}
		if (paired)
			continue;
		jd_label_section(sb, &l);
		printf("%s: only in %s\n", l.text, paths[1]);
		unpaired++;
	}
	printf("jobdiff: %u differing words, %u sections on one side alone\n", differing,
	       unpaired);
	/* The jobs differ when a word differs, or when a section one dump has the
	 * other does not: an extra buffer or extension is a difference. */
	return (differing == 0 && unpaired == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}