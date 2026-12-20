/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright © 2026 Joseph Telaak */

#ifndef PVRSGX_FW_H
#define PVRSGX_FW_H

#include <linux/bits.h>
#include <linux/types.h>

struct pvrsgx_device;
struct seq_buf;

/* Fixed device-virtual layout. */
#define PVRSGX_HEAP_3D_PARAMS		0x10000000u
#define PVRSGX_HEAP_TA_DATA		0x20000000u
#define PVRSGX_HEAP_SYNC		0x2d000000u
#define PVRSGX_HEAP_PDS_PIXEL		0x2e000000u
#define PVRSGX_HEAP_KERNEL_CODE		0x30000000u
#define PVRSGX_HEAP_PDS_VERTEX		0x30400000u
#define PVRSGX_HEAP_KERNEL_DATA		0x32000000u
#define PVRSGX_HEAP_USSE_PIXEL		0x37000000u
#define PVRSGX_HEAP_USSE_PIXEL_SIZE	0x00500000u
#define PVRSGX_HEAP_USSE_VERTEX		0x3c000000u
#define PVRSGX_HEAP_USSE_VERTEX_SIZE	0x00200000u
#define PVRSGX_HEAP_GENERAL		0x3e000000u
#define PVRSGX_HEAP_TEXTURE		0xf0000000u

/* Each USE code base register covers a 512 KiB window. */
#define PVRSGX_USSE_WINDOW_LOG2		19
#define PVRSGX_USSE_PIXEL_BASE_INDEX	0
#define PVRSGX_USSE_PIXEL_BASES		10	/* code bases 0-9 reach it */
#define PVRSGX_USSE_VERTEX_BASE_INDEX	10
#define PVRSGX_USSE_VERTEX_BASES	4	/* code bases 10-13 reach it */
#define PVRSGX_USSE_SPARE_BASE_INDEX	14
#define PVRSGX_USSE_UKERNEL_BASE_INDEX	15

/*
 * Feature bits of the microkernel file's header. The header holds them in a
 * word, so this is a word stem: the number each bit's meaning was given.
 */
/* Host control block words. */
#define HOSTCTL_INIT_STATUS		0
#define HOSTCTL_POWER_STATUS		1
#define HOSTCTL_UK_LOCKUPS		3
#define HOSTCTL_UK_TIMER_CLOCK		6
#define HOSTCTL_INTERRUPT_FLAGS		8
#define HOSTCTL_INTERRUPT_CLEAR		9
#define HOSTCTL_ASSERT_FAIL		14

#define HOSTCTL_FLAGS			15

/* HOSTCTL_FLAGS: the host writes the background object's PDS words. */
#define HOSTCTL_FLAGS_HOST_BGBLOCK_SHIFT	0
#define HOSTCTL_FLAGS_HOST_BGBLOCK_FLAG	BIT(HOSTCTL_FLAGS_HOST_BGBLOCK_SHIFT)

/*
 * init_status and power_status (docs/UKERNEL.md, the host control block):
 * single bits written by the microkernel or the host.
 */
#define HOSTCTL_INIT_STATUS_COMPLETE_SHIFT	0
#define HOSTCTL_INIT_STATUS_COMPLETE_FLAG BIT(HOSTCTL_INIT_STATUS_COMPLETE_SHIFT)
#define HOSTCTL_POWER_STATUS_POWEROFF_COMPLETE_SHIFT	3
#define HOSTCTL_POWER_STATUS_POWEROFF_COMPLETE_FLAG BIT(HOSTCTL_POWER_STATUS_POWEROFF_COMPLETE_SHIFT)

/* interrupt_flags and interrupt_clear: the same two bits in both words. */
/* Hardware recovery: a lockup the microkernel detected. */
#define HOSTCTL_INTERRUPT_HWR_SHIFT	0
#define HOSTCTL_INTERRUPT_HWR_FLAG	BIT(HOSTCTL_INTERRUPT_HWR_SHIFT)
/* Active power: idle, the host may power off. */
#define HOSTCTL_INTERRUPT_ACTIVE_POWER_SHIFT	1
#define HOSTCTL_INTERRUPT_ACTIVE_POWER_FLAG	BIT(HOSTCTL_INTERRUPT_ACTIVE_POWER_SHIFT)

#define PVRSGX_UKFW_FEATURES_CLEANUP_V2_SHIFT	0	/* accepted, unused */
#define PVRSGX_UKFW_FEATURES_CLEANUP_V2_FLAG	BIT(PVRSGX_UKFW_FEATURES_CLEANUP_V2_SHIFT)
#define PVRSGX_UKFW_FEATURES_SECURE_SHIFT	1
#define PVRSGX_UKFW_FEATURES_SECURE_FLAG	BIT(PVRSGX_UKFW_FEATURES_SECURE_SHIFT)
/* It counts finished jobs in pvrsgx_fw_ta3d_ctl.done_seq, then interrupts. */
#define PVRSGX_UKFW_FEATURES_DONE_SEQ_SHIFT	2
#define PVRSGX_UKFW_FEATURES_DONE_SEQ_FLAG	BIT(PVRSGX_UKFW_FEATURES_DONE_SEQ_SHIFT)
/*
 * Runs on list 0 with the jobs, directories from the PD table, the firmware
 * directory back on list 0 before any completion (single-context cores).
 */
#define PVRSGX_UKFW_FEATURES_SINGLE_CONTEXT_SHIFT	3
#define PVRSGX_UKFW_FEATURES_SINGLE_CONTEXT_FLAG BIT(PVRSGX_UKFW_FEATURES_SINGLE_CONTEXT_SHIFT)
/*
 * At a render's completion (partial ones too), adds the ISP's eight
 * visibility counters into the 8 words render_details.vis_results names.
 */
#define PVRSGX_UKFW_FEATURES_VIS_RESULTS_SHIFT	4
#define PVRSGX_UKFW_FEATURES_VIS_RESULTS_FLAG	BIT(PVRSGX_UKFW_FEATURES_VIS_RESULTS_SHIFT)
/*
 * SGX530: transfer command words 17-22 are ISP_ZLSCTL, the depth and stencil
 * load and store bases and BIF_ZLS_REQ_BASE (struct pvrsgx_fw_transfer_cmd).
 */
#define PVRSGX_UKFW_FEATURES_SGX530_ZLS_SHIFT	5
#define PVRSGX_UKFW_FEATURES_SGX530_ZLS_FLAG	BIT(PVRSGX_UKFW_FEATURES_SGX530_ZLS_SHIFT)
/*
 * It invalidates the data cache itself: at the start of every event task and
 * before each transfer's 3D kick. An image without it (built UK_DCU_INVAL=0)
 * leaves the host to invalidate the cache once at init, before the init kick.
 */
#define PVRSGX_UKFW_FEATURES_DCU_INVAL_SHIFT	6
#define PVRSGX_UKFW_FEATURES_DCU_INVAL_FLAG	BIT(PVRSGX_UKFW_FEATURES_DCU_INVAL_SHIFT)
/*
 * It runs PVRSGX_KCMD_RENDER_3D: a render job's 3D kicked in a render's order
 * (0x043c's handshake after the invalidates), completed on both the end of
 * render and the DPM's memory free, with the end-of-render 0x063c commit.
 */
#define PVRSGX_UKFW_FEATURES_RENDER_3D_SHIFT	7
#define PVRSGX_UKFW_FEATURES_RENDER_3D_FLAG	BIT(PVRSGX_UKFW_FEATURES_RENDER_3D_SHIFT)
/*
 * SGX544 (UK_HOST_TA_EVENTS): the events of the TA, which the host runs, are the host's alone:
 * TA_FINISHED, out of memory, TA_TERMINATE. The microkernel neither handles nor acknowledges
 * them, and the driver keeps them from starting it. A driver that didn't would have the event
 * program started without end, so the bit is one of those an older driver refuses.
 */
#define PVRSGX_UKFW_FEATURES_HOST_TA_EVENTS_SHIFT	8
#define PVRSGX_UKFW_FEATURES_HOST_TA_EVENTS_FLAG	BIT(PVRSGX_UKFW_FEATURES_HOST_TA_EVENTS_SHIFT)
/*
 * A build variant on trial (UK_XR_RELEASE_BY_HOST, sgx544_ovl_one_list): a render's 3D completes
 * at its end and keeps its pages; pvrsgx_ta.c's scene_release() returns them.
 */
#define PVRSGX_UKFW_FEATURES_RELEASE_BY_HOST_SHIFT	9
#define PVRSGX_UKFW_FEATURES_RELEASE_BY_HOST_FLAG	BIT(PVRSGX_UKFW_FEATURES_RELEASE_BY_HOST_SHIFT)
/*
 * With it (UK_HOST_EVENTS): the TA's and the DPM's events are the host's alone. The microkernel
 * neither handles nor acknowledges them, and the driver keeps them from starting it.
 */
#define PVRSGX_UKFW_FEATURES_HOST_EVENTS_SHIFT	10
#define PVRSGX_UKFW_FEATURES_HOST_EVENTS_FLAG	BIT(PVRSGX_UKFW_FEATURES_HOST_EVENTS_SHIFT)
/* 0x4a58 for an SGX544 image with these features. */
u32 pvrsgx_fw_master_events(u32 features);

int pvrsgx_fw_init(struct pvrsgx_device *sdev);
int pvrsgx_fw_pd_slot_get(struct pvrsgx_device *sdev, u32 pd);
void pvrsgx_fw_pd_slot_put(struct pvrsgx_device *sdev, int slot);
void pvrsgx_fw_fini(struct pvrsgx_device *sdev);
int pvrsgx_fw_start(struct pvrsgx_device *sdev);
#if IS_ENABLED(CONFIG_DRM_POWERVR_SGX_BRINGUP_PROBES)
void pvrsgx_probe_init_regs(struct pvrsgx_device *sdev);
void pvrsgx_probe_init_late(struct pvrsgx_device *sdev);
#else
/* Without the bring-up probes there are no init writes to make. */
static inline void pvrsgx_probe_init_regs(struct pvrsgx_device *sdev) { }
static inline void pvrsgx_probe_init_late(struct pvrsgx_device *sdev) { }
#endif
struct seq_file;
void pvrsgx_fw_show_map(struct seq_file *m, struct pvrsgx_device *sdev);
int pvrsgx_fw_restart(struct pvrsgx_device *sdev);
void pvrsgx_fw_clock_changed(struct pvrsgx_device *sdev);
void pvrsgx_fw_stop(struct pvrsgx_device *sdev);
void pvrsgx_fw_halt(struct pvrsgx_device *sdev);
u32 pvrsgx_fw_hostctl(struct pvrsgx_device *sdev, unsigned int word);
void pvrsgx_fw_hostctl_set(struct pvrsgx_device *sdev, unsigned int word, u32 v);
void pvrsgx_fw_dump(struct seq_buf *sb, struct pvrsgx_device *sdev, unsigned int b,
		    const char *name);

/* Word i of the probe_kpage page: an address in the hole below the kernel code heap. */
#define PROBE_KPAGE_WORD(i)	(0x0e900000u + (i) * 0x100)

#endif /* PVRSGX_FW_H */
