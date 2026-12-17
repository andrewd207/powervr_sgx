// SPDX-License-Identifier: GPL-2.0-only
/* Copyright © 2026 Andrew Haines */

/*
 * Per-job GPU-side timing: SGX_CR_TIMER and the perf counter block read through
 * every bank at the kick and at completion, for debugfs. Reads only: no
 * register is written and clock gating is left alone. The timer's rate and
 * which banks see it are not known yet, so every sample keeps the raw values
 * from bank 0, core 0 and core 1.
 */

#include <drm/drm_debugfs.h>
#include <drm/drm_drv.h>

#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>

#include <uapi/drm/powervr_sgx_drm.h>

#include "pvrsgx_debugfs.h"
#include "pvrsgx_device.h"
#include "pvrsgx_gputime.h"
#include "pvrsgx_hw.h"
#include "pvrsgx_job.h"
#include "pvrsgx_regs.h"

static bool pvrsgx_job_timing;
module_param_named(job_timing, pvrsgx_job_timing, bool, 0644);
MODULE_PARM_DESC(job_timing,
		 "Record SGX_CR_TIMER and the perf counters around each job, for debugfs (default off)");

static_assert(SGX544_CR_0B7C - SGX544_CR_0B40 ==
	      (SGX544_CR_0B40_WORDS - 1) * sizeof(u32));
static_assert(PVRSGX_GPUTIME_PERF_WORDS == SGX544_CR_0B40_WORDS);

/* SGX_CR_TIMER through bank 0, core 0's bank and core 1's bank. */
static void gputime_read_timer(struct pvrsgx_device *sdev,
			       u32 out[PVRSGX_GPUTIME_BANKS])
{
	out[PVRSGX_GPUTIME_BANK0] = sgx_rd(sdev, SGX_CR_TIMER);
	if (!sdev->family->mp) {
		out[PVRSGX_GPUTIME_CORE0] = out[PVRSGX_GPUTIME_BANK0];
		out[PVRSGX_GPUTIME_CORE1] = 0;
		return;
	}
	out[PVRSGX_GPUTIME_CORE0] = sgx_rd_core(sdev, 0, SGX_CR_TIMER);
	out[PVRSGX_GPUTIME_CORE1] = sdev->num_cores > 1 ?
		sgx_rd_core(sdev, 1, SGX_CR_TIMER) : 0;
}

static void gputime_read_perf_bank(struct pvrsgx_device *sdev, u32 base,
				   u32 out[PVRSGX_GPUTIME_PERF_WORDS])
{
	for (unsigned int i = 0; i < PVRSGX_GPUTIME_PERF_WORDS; i++)
		out[i] = sgx_rd(sdev, base + SGX544_CR_0B40 + i * sizeof(u32));
}

/* The read-only perf counter block through bank 0, core 0's bank and core 1's bank. */
static void gputime_read_perf(struct pvrsgx_device *sdev,
			      u32 out[PVRSGX_GPUTIME_BANKS][PVRSGX_GPUTIME_PERF_WORDS])
{
	memset(out, 0, sizeof(*out) * PVRSGX_GPUTIME_BANKS);
	gputime_read_perf_bank(sdev, 0, out[PVRSGX_GPUTIME_BANK0]);
	if (!sdev->family->mp) {
		memcpy(out[PVRSGX_GPUTIME_CORE0], out[PVRSGX_GPUTIME_BANK0],
		       sizeof(out[PVRSGX_GPUTIME_BANK0]));
		return;
	}
	gputime_read_perf_bank(sdev, pvrsgx_core_bank(sdev, 0),
			       out[PVRSGX_GPUTIME_CORE0]);
	if (sdev->num_cores > 1)
		gputime_read_perf_bank(sdev, pvrsgx_core_bank(sdev, 1),
				       out[PVRSGX_GPUTIME_CORE1]);
}

int pvrsgx_gputime_init(struct pvrsgx_device *sdev)
{
	struct pvrsgx_gputime_ring *ring = &sdev->gputime;

	spin_lock_init(&ring->lock);
	ring->entries = kvcalloc(PVRSGX_GPUTIME_RING_ENTRIES, sizeof(*ring->entries),
				 GFP_KERNEL);
	if (!ring->entries)
		return -ENOMEM;
	ring->next = 0;
	ring->count = 0;
	return 0;
}

void pvrsgx_gputime_fini(struct pvrsgx_device *sdev)
{
	kvfree(sdev->gputime.entries);
	sdev->gputime.entries = NULL;
	sdev->gputime.next = 0;
	sdev->gputime.count = 0;
}

void pvrsgx_gputime_job_start(struct pvrsgx_device *sdev, struct pvrsgx_job *job)
{
	if (!READ_ONCE(pvrsgx_job_timing) || !sdev->gputime.entries)
		return;
	job->gputime.id = job->hw_fence ? job->hw_fence->seqno : 0;
	job->gputime.start_ns = job->start_ns;
	gputime_read_timer(sdev, job->gputime.start_timer);
	gputime_read_perf(sdev, job->gputime.start_perf);
	job->gputime.valid = true;
}

static void gputime_job_end(struct pvrsgx_device *sdev, struct pvrsgx_job *job, u64 end_ns)
{
	struct pvrsgx_gputime_entry entry = {};
	struct pvrsgx_gputime_ring *ring = &sdev->gputime;
	u32 end_perf[PVRSGX_GPUTIME_BANKS][PVRSGX_GPUTIME_PERF_WORDS];
	unsigned long flags;

	if (!job->gputime.valid)
		return;
	job->gputime.valid = false;

	entry.id = job->gputime.id;
	entry.start_ns = job->gputime.start_ns;
	entry.end_ns = end_ns;
	entry.delta_ns = end_ns >= entry.start_ns ? end_ns - entry.start_ns : 0;
	entry.type = job->type;
	entry.cores = sdev->num_cores;
	memcpy(entry.start_timer, job->gputime.start_timer, sizeof(entry.start_timer));
	gputime_read_timer(sdev, entry.end_timer);
	gputime_read_perf(sdev, end_perf);
	for (unsigned int b = 0; b < PVRSGX_GPUTIME_BANKS; b++)
		for (unsigned int i = 0; i < PVRSGX_GPUTIME_PERF_WORDS; i++)
			entry.perf_delta[b][i] = end_perf[b][i] -
						 job->gputime.start_perf[b][i];

	spin_lock_irqsave(&ring->lock, flags);
	ring->entries[ring->next] = entry;
	ring->next = (ring->next + 1) % PVRSGX_GPUTIME_RING_ENTRIES;
	if (ring->count < PVRSGX_GPUTIME_RING_ENTRIES)
		ring->count++;
	spin_unlock_irqrestore(&ring->lock, flags);
}

/*
 * Called with reset_lock held and @finished off the active list, before their
 * fences signal: the hardware is awake and still ours to read.
 */
void pvrsgx_gputime_jobs_done(struct pvrsgx_device *sdev, struct list_head *finished)
{
	struct pvrsgx_job *job;

	if (!READ_ONCE(pvrsgx_job_timing) || !sdev->gputime.entries ||
	    !READ_ONCE(sdev->powered))
		return;
	list_for_each_entry(job, finished, node)
		gputime_job_end(sdev, job, ktime_get_ns());
}

#if IS_ENABLED(CONFIG_DEBUG_FS)

static const char *const gputime_bank_names[PVRSGX_GPUTIME_BANKS] = {
	[PVRSGX_GPUTIME_BANK0] = "bank0",
	[PVRSGX_GPUTIME_CORE0] = "core0",
	[PVRSGX_GPUTIME_CORE1] = "core1",
};

static const char *gputime_job_kind(u32 type)
{
	switch (type) {
	case DRM_POWERVR_SGX_JOB_TYPE_RENDER:
		return "render";
	case DRM_POWERVR_SGX_JOB_TYPE_TRANSFER:
		return "transfer";
	case DRM_POWERVR_SGX_JOB_TYPE_NULL:
		return "null";
	default:
		return "unknown";
	}
}

static void gputime_copy_ring(struct pvrsgx_gputime_ring *ring,
			      struct pvrsgx_gputime_entry *snap, unsigned int *out_count)
{
	unsigned int count, start, i;
	unsigned long flags;

	*out_count = 0;
	if (!ring->entries)
		return;
	spin_lock_irqsave(&ring->lock, flags);
	count = ring->count;
	start = (ring->next + PVRSGX_GPUTIME_RING_ENTRIES - count) %
		PVRSGX_GPUTIME_RING_ENTRIES;
	for (i = 0; i < count; i++)
		snap[i] = ring->entries[(start + i) % PVRSGX_GPUTIME_RING_ENTRIES];
	spin_unlock_irqrestore(&ring->lock, flags);
	*out_count = count;
}

static struct pvrsgx_gputime_entry *gputime_alloc_snapshot(void)
{
	return kvcalloc(PVRSGX_GPUTIME_RING_ENTRIES,
			sizeof(struct pvrsgx_gputime_entry), GFP_KERNEL);
}

int pvrsgx_gputime_job_times_show(struct seq_file *m, void *unused)
{
	struct drm_debugfs_entry *entry = m->private;
	struct pvrsgx_device *sdev = to_pvrsgx_device(entry->dev);
	struct pvrsgx_gputime_entry *snap;
	unsigned int count, i;
	int idx;

	snap = gputime_alloc_snapshot();
	if (!snap)
		return -ENOMEM;
	if (!drm_dev_enter(entry->dev, &idx)) {
		kvfree(snap);
		return -ENODEV;
	}
	gputime_copy_ring(&sdev->gputime, snap, &count);
	drm_dev_exit(idx);

	seq_printf(m, "# pvrsgx job times: %u of %u jobs, job_timing=%d\n",
		   count, PVRSGX_GPUTIME_RING_ENTRIES, READ_ONCE(pvrsgx_job_timing));
	seq_puts(m, "# timer delta = (u32)(end - start); raw timer values per bank\n");
	seq_puts(m, "# id kind cores start_bank0 end_bank0 delta_bank0 start_core0 end_core0 delta_core0 start_core1 end_core1 delta_core1 start_ns end_ns delta_ns\n");
	for (i = 0; i < count; i++) {
		const struct pvrsgx_gputime_entry *e = &snap[i];

		seq_printf(m, "%llu %s %u 0x%08x 0x%08x %u 0x%08x 0x%08x %u 0x%08x 0x%08x %u %llu %llu %llu\n",
			   (unsigned long long)e->id, gputime_job_kind(e->type),
			   e->cores,
			   e->start_timer[PVRSGX_GPUTIME_BANK0],
			   e->end_timer[PVRSGX_GPUTIME_BANK0],
			   (u32)(e->end_timer[PVRSGX_GPUTIME_BANK0] -
				 e->start_timer[PVRSGX_GPUTIME_BANK0]),
			   e->start_timer[PVRSGX_GPUTIME_CORE0],
			   e->end_timer[PVRSGX_GPUTIME_CORE0],
			   (u32)(e->end_timer[PVRSGX_GPUTIME_CORE0] -
				 e->start_timer[PVRSGX_GPUTIME_CORE0]),
			   e->start_timer[PVRSGX_GPUTIME_CORE1],
			   e->end_timer[PVRSGX_GPUTIME_CORE1],
			   (u32)(e->end_timer[PVRSGX_GPUTIME_CORE1] -
				 e->start_timer[PVRSGX_GPUTIME_CORE1]),
			   (unsigned long long)e->start_ns,
			   (unsigned long long)e->end_ns,
			   (unsigned long long)e->delta_ns);
	}
	kvfree(snap);
	return 0;
}

/* Read on demand: two SGX_CR_TIMER samples, PVRSGX_GPUTIME_CAL_MS apart. */
int pvrsgx_gputime_timer_cal_show(struct seq_file *m, void *unused)
{
	struct drm_debugfs_entry *entry = m->private;
	struct pvrsgx_device *sdev = to_pvrsgx_device(entry->dev);
	u32 t0[PVRSGX_GPUTIME_BANKS], t1[PVRSGX_GPUTIME_BANKS];
	u64 k0, k1, elapsed_ns;
	int idx, err;

	err = pvrsgx_debugfs_hw_get(sdev, &idx);
	if (err)
		return err;
	k0 = ktime_get_ns();
	gputime_read_timer(sdev, t0);
	msleep(PVRSGX_GPUTIME_CAL_MS);
	k1 = ktime_get_ns();
	gputime_read_timer(sdev, t1);
	pvrsgx_debugfs_hw_put(sdev, idx);

	elapsed_ns = k1 >= k0 ? k1 - k0 : 0;
	seq_printf(m, "GPU clock %u Hz, ktime delta %llu ns\n",
		   pvrsgx_clock_hz(sdev), (unsigned long long)elapsed_ns);
	for (unsigned int b = 0; b < PVRSGX_GPUTIME_BANKS; b++) {
		u32 delta = t1[b] - t0[b];
		s32 sdelta = (s32)delta;
		u32 magnitude = sdelta < 0 ? 0u - delta : delta;
		u64 ticks_per_s = elapsed_ns ?
			div64_u64((u64)magnitude * NSEC_PER_SEC, elapsed_ns) : 0;

		seq_printf(m, "%-5s start 0x%08x end 0x%08x delta %u (signed %d) ticks/s %llu\n",
			   gputime_bank_names[b], t0[b], t1[b], delta, sdelta,
			   (unsigned long long)ticks_per_s);
	}
	return 0;
}

int pvrsgx_gputime_perf_show(struct seq_file *m, void *unused)
{
	struct drm_debugfs_entry *entry = m->private;
	struct pvrsgx_device *sdev = to_pvrsgx_device(entry->dev);
	u32 cur[PVRSGX_GPUTIME_BANKS][PVRSGX_GPUTIME_PERF_WORDS];
	struct pvrsgx_gputime_entry *snap;
	unsigned int count, i, b, w;
	int idx, err;

	err = pvrsgx_debugfs_hw_get(sdev, &idx);
	if (err)
		return err;
	gputime_read_perf(sdev, cur);
	pvrsgx_debugfs_hw_put(sdev, idx);

	seq_puts(m, "# perf counters 0x0b40-0x0b7c, read only\n");
	seq_puts(m, "# offset bank0 core0 core1\n");
	for (w = 0; w < PVRSGX_GPUTIME_PERF_WORDS; w++)
		seq_printf(m, "0x%04x 0x%08x 0x%08x 0x%08x\n",
			   SGX544_CR_0B40 + w * sizeof(u32),
			   cur[PVRSGX_GPUTIME_BANK0][w], cur[PVRSGX_GPUTIME_CORE0][w],
			   cur[PVRSGX_GPUTIME_CORE1][w]);

	snap = gputime_alloc_snapshot();
	if (!snap)
		return -ENOMEM;
	if (!drm_dev_enter(entry->dev, &idx)) {
		kvfree(snap);
		return -ENODEV;
	}
	gputime_copy_ring(&sdev->gputime, snap, &count);
	drm_dev_exit(idx);

	seq_printf(m, "# job perf deltas: %u jobs, job_timing=%d\n",
		   count, READ_ONCE(pvrsgx_job_timing));
	for (i = 0; i < count; i++) {
		const struct pvrsgx_gputime_entry *e = &snap[i];

		seq_printf(m, "job %llu %s cores %u\n", (unsigned long long)e->id,
			   gputime_job_kind(e->type), e->cores);
		for (b = 0; b < PVRSGX_GPUTIME_BANKS; b++) {
			seq_printf(m, "  %s", gputime_bank_names[b]);
			for (w = 0; w < PVRSGX_GPUTIME_PERF_WORDS; w++)
				seq_printf(m, " 0x%08x", e->perf_delta[b][w]);
			seq_puts(m, "\n");
		}
	}
	kvfree(snap);
	return 0;
}

#endif /* CONFIG_DEBUG_FS */
