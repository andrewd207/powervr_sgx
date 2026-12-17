/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright © 2026 Andrew Haines */

#ifndef PVRSGX_GPUTIME_H
#define PVRSGX_GPUTIME_H

#include <linux/list.h>
#include <linux/spinlock.h>
#include <linux/types.h>

struct pvrsgx_device;
struct pvrsgx_job;
struct seq_file;

/* The register banks a job's timing sample is read through. */
enum pvrsgx_gputime_bank {
	PVRSGX_GPUTIME_BANK0 = 0,
	PVRSGX_GPUTIME_CORE0,
	PVRSGX_GPUTIME_CORE1,
	PVRSGX_GPUTIME_BANKS,
};

/* Completed jobs kept for debugfs. */
#define PVRSGX_GPUTIME_RING_ENTRIES	256
/* Words in the read-only perf counter block, 0x0b40-0x0b7c. */
#define PVRSGX_GPUTIME_PERF_WORDS	16
/* The two calibration samples are this far apart. */
#define PVRSGX_GPUTIME_CAL_MS		100

/**
 * struct pvrsgx_gputime_job - A job's timing state from kick to completion
 */
struct pvrsgx_gputime_job {
	/** @valid: The kick sample was taken with job_timing on. */
	bool valid;
	/** @id: The job's fence sequence number. */
	u64 id;
	/** @start_ns: ktime at the kick. */
	u64 start_ns;
	/** @start_timer: SGX_CR_TIMER through bank 0, core 0 and core 1. */
	u32 start_timer[PVRSGX_GPUTIME_BANKS];
	/** @start_perf: The perf counter block through each bank at the kick. */
	u32 start_perf[PVRSGX_GPUTIME_BANKS][PVRSGX_GPUTIME_PERF_WORDS];
};

/**
 * struct pvrsgx_gputime_entry - One completed job's timing sample
 */
struct pvrsgx_gputime_entry {
	/** @id: The job's fence sequence number. */
	u64 id;
	/** @start_ns: ktime at the kick. */
	u64 start_ns;
	/** @end_ns: ktime when the job was found complete. */
	u64 end_ns;
	/** @delta_ns: @end_ns - @start_ns. */
	u64 delta_ns;
	/** @type: enum drm_powervr_sgx_job_type. */
	u32 type;
	/** @cores: pvrsgx_device.num_cores when the job ran. */
	u32 cores;
	/** @start_timer: SGX_CR_TIMER through bank 0, core 0 and core 1 at the kick. */
	u32 start_timer[PVRSGX_GPUTIME_BANKS];
	/** @end_timer: The same at completion. */
	u32 end_timer[PVRSGX_GPUTIME_BANKS];
	/** @perf_delta: (end - start) of each perf counter, per bank. */
	u32 perf_delta[PVRSGX_GPUTIME_BANKS][PVRSGX_GPUTIME_PERF_WORDS];
};

/**
 * struct pvrsgx_gputime_ring - A device's completed job samples
 */
struct pvrsgx_gputime_ring {
	/** @lock: Protects @entries, @next and @count. */
	spinlock_t lock;
	/** @entries: The ring, or NULL on a hw-only device. */
	struct pvrsgx_gputime_entry *entries;
	/** @next: Slot the next sample goes to. */
	unsigned int next;
	/** @count: Samples in the ring, at most %PVRSGX_GPUTIME_RING_ENTRIES. */
	unsigned int count;
};

int pvrsgx_gputime_init(struct pvrsgx_device *sdev);
void pvrsgx_gputime_fini(struct pvrsgx_device *sdev);
void pvrsgx_gputime_job_start(struct pvrsgx_device *sdev, struct pvrsgx_job *job);
void pvrsgx_gputime_jobs_done(struct pvrsgx_device *sdev, struct list_head *finished);

#if IS_ENABLED(CONFIG_DEBUG_FS)
int pvrsgx_gputime_job_times_show(struct seq_file *m, void *unused);
int pvrsgx_gputime_timer_cal_show(struct seq_file *m, void *unused);
int pvrsgx_gputime_perf_show(struct seq_file *m, void *unused);
#endif

#endif /* PVRSGX_GPUTIME_H */
