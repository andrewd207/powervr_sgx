/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Joseph Telaak */
/* LD_PRELOAD (musl --preload): print each SUBMIT_JOBS job's command, its extensions and
 * kicks as words, and 48 words at every address in them that a CPU-mapped buffer holds. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "powervr_sgx_drm.h"

#define MAX_BOS 512
#define DUMP_WORDS 48
static struct { uint32_t handle; uint64_t off, va, size; void *cpu; } bos[MAX_BOS];
static int nbos;

static int find_handle(uint32_t h)
{
	for (int i = 0; i < nbos; i++)
		if (bos[i].handle == h)
			return i;
	if (nbos == MAX_BOS)
		return -1;
	bos[nbos].handle = h;
	return nbos++;
}

void *mmap(void *a, size_t len, int prot, int fl, int fd, off_t off)
{
	void *p = (void *)syscall(SYS_mmap2, a, len, prot, fl, fd, (unsigned long)(off >> 12));
	if ((long)p < 0 && (long)p > -4096) { return MAP_FAILED; }
	for (int i = 0; i < nbos; i++)
		if (bos[i].off == (uint64_t)off && off)
			bos[i].cpu = p;
	return p;
}

static void *cpu_of(uint64_t va)
{
	for (int i = 0; i < nbos; i++)
		if (bos[i].cpu && va >= bos[i].va && va < bos[i].va + bos[i].size)
			return (char *)bos[i].cpu + (va - bos[i].va);
	return NULL;
}

static void words(const char *what, const void *p, unsigned n)
{
	const uint32_t *w = p;
	fprintf(stderr, "jd %s:", what);
	for (unsigned i = 0; i < n; i++)
		fprintf(stderr, "%s%08x", i % 8 ? " " : "\njd   ", w[i]);
	fprintf(stderr, "\n");
}

#define BO_DUMP_MAX 0x10000u
static uint32_t dumped[MAX_BOS]; static int ndumped;
/* the whole buffer holding va, its nonzero 8-word lines, once per submit */
static void dump_bo(uint32_t va)
{
	for (int i = 0; i < nbos; i++) {
		if (!bos[i].cpu || va < bos[i].va || va >= bos[i].va + bos[i].size)
			continue;
		for (int k = 0; k < ndumped; k++)
			if (dumped[k] == bos[i].va)
				return;
		if (ndumped < MAX_BOS)
			dumped[ndumped++] = bos[i].va;
		uint32_t n = bos[i].size < BO_DUMP_MAX ? bos[i].size : BO_DUMP_MAX;
		const uint32_t *w = bos[i].cpu;
		fprintf(stderr, "jd bo %08x +%x\n", (uint32_t)bos[i].va, (uint32_t)bos[i].size);
		for (uint32_t o = 0; o < n / 4; o += 8) {
			int nz = 0;
			for (int j = 0; j < 8; j++) nz |= w[o + j] != 0;
			if (!nz) continue;
			fprintf(stderr, "jd  %08x:", (uint32_t)bos[i].va + o * 4);
			for (int j = 0; j < 8; j++) fprintf(stderr, " %08x", w[o + j]);
			fprintf(stderr, "\n");
		}
		return;
	}
}

static void follow(const void *p, unsigned bytes)
{
	const uint32_t *w = p;
	for (unsigned i = 0; i + 1 < bytes / 4; i++) {
		uint32_t va = w[i];
		void *c = va >= 0x1000 ? cpu_of(va) : NULL;
		char t[32];
		if (!c)
			continue;
		(void)t;
		dump_bo(va);
	}
}

int ioctl(int fd, unsigned long req, ...)
{
	va_list ap; void *arg; long r;
	va_start(ap, req); arg = va_arg(ap, void *); va_end(ap);
	if (req == DRM_IOCTL_POWERVR_SGX_SUBMIT_JOBS && getenv("JD_PATCH")) {
		/* JD_PATCH=va=val,...: words changed in CPU-mapped buffers before the submit */
		char buf[2048], *save, *t;
		snprintf(buf, sizeof buf, "%s", getenv("JD_PATCH"));
		for (t = strtok_r(buf, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
			uint32_t va = strtoul(t, NULL, 16), v;
			char *eq = strchr(t, '=');
			uint32_t *c = eq ? cpu_of(va) : NULL;
			if (!c) { fprintf(stderr, "jd patch %s: not mapped\n", t); continue; }
			v = strtoul(eq + 1, NULL, 16);
			fprintf(stderr, "jd patch %08x: %08x -> %08x\n", va, *c, v);
			*c = v;
		}
		__sync_synchronize();
	}
	if (req == DRM_IOCTL_POWERVR_SGX_SUBMIT_JOBS) {
		struct drm_powervr_sgx_ioctl_submit_jobs_args *a = arg;
		ndumped = 0;
		for (unsigned j = 0; j < a->jobs.count; j++) {
			struct drm_powervr_sgx_job *jb = (void *)(uintptr_t)(a->jobs.array + j * a->jobs.stride);
			struct drm_powervr_sgx_cmd_head *h = (void *)(uintptr_t)jb->cmd;
			fprintf(stderr, "jd job type %u flags 0x%x kicks %u rtds %u\n", jb->type, jb->flags,
				jb->ta_kicks.count, jb->rt_dataset_handle);
			words("cmd", h, h->size / 4);
			follow(h, h->size);
			for (struct drm_powervr_sgx_ext *e = (void *)(uintptr_t)h->extensions; e;
			     e = (void *)(uintptr_t)e->next) {
				char t[32]; snprintf(t, sizeof t, "ext %u", e->name);
				words(t, e, 10);
				follow(e, 40);
			}
			for (unsigned k = 0; k < jb->ta_kicks.count; k++) {
				struct drm_powervr_sgx_cmd_head *kh = (void *)(uintptr_t)(jb->ta_kicks.array + k * jb->ta_kicks.stride);
				words("kick", kh, kh->size / 4);
				follow(kh, kh->size);
			}
		}
	}
	if (req == DRM_IOCTL_POWERVR_SGX_UPLOAD_CODE) {
		struct drm_powervr_sgx_ioctl_upload_code_args *u = arg;
		uint64_t va = 0;
		for (int i = 0; i < nbos; i++)
			if (bos[i].handle == u->handle)
				va = bos[i].va;
		fprintf(stderr, "jd code %08x +%x\n", (uint32_t)(va + u->offset), (uint32_t)u->size);
		const uint32_t *w = (void *)(uintptr_t)u->pointer;
		for (uint32_t o = 0; o < u->size / 4; o += 8) {
			fprintf(stderr, "jd  %08x:", (uint32_t)(va + u->offset) + o * 4);
			for (uint32_t j = 0; j < 8 && o + j < u->size / 4; j++) fprintf(stderr, " %08x", w[o + j]);
			fprintf(stderr, "\n");
		}
	}
	if (req == DRM_IOCTL_POWERVR_SGX_CREATE_RT_DATASET || req == DRM_IOCTL_POWERVR_SGX_CREATE_CONTEXT ||
	    req == DRM_IOCTL_POWERVR_SGX_CREATE_VM_CONTEXT) {
		char t[32];
		snprintf(t, sizeof t, "ioctl %02lx", (req >> 0) & 0xff);
		words(t, arg, ((req >> 16) & 0x3fff) / 4);
	}
	/* JD_NOSUBMIT: words only, the GPU never sees the job */
	if (req == DRM_IOCTL_POWERVR_SGX_SUBMIT_JOBS && getenv("JD_NOSUBMIT")) {
		extern int *__errno_location(void);
		*__errno_location() = EIO;
		return -1;
	}
	r = syscall(SYS_ioctl, fd, req, arg);
	if (r < 0 && r > -4096) { errno_fix: ; }
	if (r == 0 && req == DRM_IOCTL_POWERVR_SGX_GET_BO_MMAP_OFFSET) {
		struct drm_powervr_sgx_ioctl_get_bo_mmap_offset_args *m = arg;
		int i = find_handle(m->handle);
		if (i >= 0) bos[i].off = m->offset;
	}
	if (r == 0 && req == DRM_IOCTL_POWERVR_SGX_VM_BIND) {
		struct drm_powervr_sgx_ioctl_vm_bind_args *b = arg;
		for (unsigned i = 0; i < b->ops.count; i++) {
			struct drm_powervr_sgx_vm_bind_op *o = (void *)(uintptr_t)(b->ops.array + i * b->ops.stride);
			if (o->op == DRM_POWERVR_SGX_VM_BIND_OP_MAP && !(o->device_addr & 0x80000000u && o->device_addr < 0xc0000000u)) {
				int k = find_handle(o->handle);
				if (k >= 0) { bos[k].va = o->device_addr; bos[k].size = o->size; }
			}
		}
	}
	if (r < 0 && r > -4096) { extern int *__errno_location(void); *__errno_location() = -r; return -1; }
	return r;
}
