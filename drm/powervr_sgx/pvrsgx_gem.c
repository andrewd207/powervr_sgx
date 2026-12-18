// SPDX-License-Identifier: GPL-2.0-only
/* Copyright © 2026 Joseph Telaak */

#include <drm/drm_device.h>
#include <drm/drm_gem.h>
#include <drm/drm_prime.h>
#include <drm/drm_print.h>
#include <drm/drm_vma_manager.h>

#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/dma-resv.h>
#include <linux/pagemap.h>
#include <linux/scatterlist.h>
#include <linux/sizes.h>
#include <linux/slab.h>

#include <uapi/drm/powervr_sgx_drm.h>

#include "pvrsgx_cache.h"
#include "pvrsgx_drv.h"
#include "pvrsgx_gem.h"

/* The GPU has 32-bit physical addresses and a 4 GiB address space. */
#define PVRSGX_BO_MAX_SIZE	SZ_1G

/* The scatterlist hands out one page at a time, so one page is cleaned at a time. */
#define PVRSGX_BO_ZERO_BATCH	1

/*
 * Clear an object's pages before a client gets it.
 *
 * A code object's contents arrive only through UPLOAD_CODE, one range at a
 * time (pvrsgx_validate.c), and it cannot be mmap'd, so a client has no way to
 * write the rest of it: every byte past the ranges it uploaded is whatever the
 * pages held from the object that had them before. A job whose program or task
 * reaches past what the client wrote then reads that (sgx544-a31.md, "Stale
 * state across jobs"). shmem zeroes its pages too; this is the clear the driver
 * owns, next to the allocation that made them.
 *
 * The clear goes through the pages' linear map, which stays cacheable on ARM
 * (pvrsgx_cache.h), so every page's lines are dirty when the clear ends and the
 * GPU, which does not snoop the CPU caches, would read the page's old contents.
 * Each page is written back and invalidated once after the clear, as
 * pvrsgx_kmem_alloc() does for the pages it allocates. Without that the zeros
 * never reach memory, and the lines' write-back lands whenever the page is
 * reclaimed — after the client has written its own code and data through the
 * write-combined mapping, which it then puts the zeros over.
 */
static int pvrsgx_bo_zero(struct device *dev, struct sg_table *sgt)
{
	struct sg_page_iter piter;
	struct page *page;
	int err;

	for_each_sg_page(sgt->sgl, &piter, sgt->orig_nents, 0) {
		page = sg_page_iter_page(&piter);
		memset(page_address(page), 0, PAGE_SIZE);
		err = pvrsgx_pages_wc(dev, &page, PVRSGX_BO_ZERO_BATCH);
		if (err)
			return err;
	}
	return 0;
}

/*
 * A contiguous object (%DRM_POWERVR_SGX_BO_CONTIGUOUS): its memory from the
 * contiguous memory area through the DMA API, zeroed there, with its caches
 * written back by the allocation. The shmem object gets that memory's pages and
 * sg table now and holds them until the free (pvrsgx_bo_contiguous_free()): the
 * pages' use count starts at one that no unpin or unmap drops, so the shmem
 * helpers never ask the object's shmem file for pages. Everything else, the
 * GPU's mapping (the sg table), the CPU's write-combined mappings and PRIME,
 * goes through the helpers as for any object. A display controller importing
 * the dma-buf sees one contiguous range.
 */
static int pvrsgx_bo_contiguous(struct drm_device *drm, struct drm_gem_shmem_object *shmem)
{
	struct pvrsgx_bo *bo = to_pvrsgx_bo(&shmem->base);
	size_t size = shmem->base.size;
	unsigned int n = size >> PAGE_SHIFT;
	struct sg_table one, *sgt;
	struct page **pages, *first;
	int err;

	bo->contig_cpu = dma_alloc_wc(drm->dev, size, &bo->contig_dma, GFP_KERNEL | __GFP_NOWARN);
	if (!bo->contig_cpu)
		return -ENOMEM;
	/* The memory's first page: one entry of the allocation's own sg table. */
	err = dma_get_sgtable(drm->dev, &one, bo->contig_cpu, bo->contig_dma, size);
	if (err)
		goto err_free;
	first = sg_page(one.sgl);
	sg_free_table(&one);

	pages = kvmalloc_array(n, sizeof(*pages), GFP_KERNEL);
	if (!pages) {
		err = -ENOMEM;
		goto err_free;
	}
	for (unsigned int i = 0; i < n; i++)
		pages[i] = first + i;

	sgt = drm_prime_pages_to_sg(drm, pages, n);
	if (IS_ERR(sgt)) {
		err = PTR_ERR(sgt);
		goto err_pages;
	}
	err = dma_map_sgtable(drm->dev, sgt, DMA_BIDIRECTIONAL, 0);
	if (err)
		goto err_sgt;

	dma_resv_lock(shmem->base.resv, NULL);
	shmem->pages = pages;
	refcount_set(&shmem->pages_use_count, 1);
	shmem->sgt = sgt;
	dma_resv_unlock(shmem->base.resv);
	return 0;

err_sgt:
	sg_free_table(sgt);
	kfree(sgt);
err_pages:
	kvfree(pages);
err_free:
	dma_free_wc(drm->dev, size, bo->contig_cpu, bo->contig_dma);
	bo->contig_cpu = NULL;
	return err;
}

/*
 * A contiguous object's memory goes back before the shmem helpers' free, which
 * then finds no pages or sg table of its own to release.
 */
static void pvrsgx_bo_contiguous_free(struct drm_gem_object *obj)
{
	struct drm_gem_shmem_object *shmem = to_drm_gem_shmem_obj(obj);
	struct pvrsgx_bo *bo = to_pvrsgx_bo(obj);

	dma_resv_lock(obj->resv, NULL);
	/* Only the creation's use is left: every pin, vmap and mmap has gone. */
	drm_WARN_ON(obj->dev, refcount_read(&shmem->pages_use_count) != 1);
	dma_unmap_sgtable(obj->dev->dev, shmem->sgt, DMA_BIDIRECTIONAL, 0);
	sg_free_table(shmem->sgt);
	kfree(shmem->sgt);
	shmem->sgt = NULL;
	kvfree(shmem->pages);
	shmem->pages = NULL;
	refcount_set(&shmem->pages_use_count, 0);
	dma_resv_unlock(obj->resv);
	dma_free_wc(obj->dev->dev, obj->size, bo->contig_cpu, bo->contig_dma);
	bo->contig_cpu = NULL;
}

/* A code object's contents are validated: no other way to reach them. */
static struct dma_buf *pvrsgx_gem_export(struct drm_gem_object *obj, int flags)
{
	if (to_pvrsgx_bo(obj)->flags & DRM_POWERVR_SGX_BO_CODE)
		return ERR_PTR(-EPERM);
	return drm_gem_prime_export(obj, flags);
}

/* Every CPU mapping, the dma-buf's included, needs ALLOW_CPU_ACCESS. */
static int pvrsgx_gem_mmap(struct drm_gem_object *obj, struct vm_area_struct *vma)
{
	if (!(to_pvrsgx_bo(obj)->flags & DRM_POWERVR_SGX_BO_ALLOW_CPU_ACCESS))
		return -EINVAL;
	return drm_gem_shmem_object_mmap(obj, vma);
}

static void pvrsgx_gem_free(struct drm_gem_object *obj)
{
	struct pvrsgx_bo *bo = to_pvrsgx_bo(obj);

	if (drm_gem_is_imported(obj) && !iosys_map_is_null(&bo->import_map))
		dma_buf_vunmap_unlocked(obj->import_attach->dmabuf, &bo->import_map);
	if (bo->contig_cpu)
		pvrsgx_bo_contiguous_free(obj);
	drm_gem_shmem_object_free(obj);
}

/*
 * For fdinfo's memory stats: resident once it has pages (an import, its
 * exporter's). Nothing is purgeable: the uAPI has no madvise. Active, the core
 * reads from the reservation, where jobs' fences are only bookkeeping.
 */
static enum drm_gem_object_status pvrsgx_gem_status(struct drm_gem_object *obj)
{
	if (drm_gem_is_imported(obj) || READ_ONCE(to_drm_gem_shmem_obj(obj)->pages))
		return DRM_GEM_OBJECT_RESIDENT;
	return 0;
}

static size_t pvrsgx_gem_rss(struct drm_gem_object *obj)
{
	return pvrsgx_gem_status(obj) & DRM_GEM_OBJECT_RESIDENT ? obj->size : 0;
}

static const struct drm_gem_object_funcs pvrsgx_gem_funcs = {
	.free = pvrsgx_gem_free,
	.export = pvrsgx_gem_export,
	.print_info = drm_gem_shmem_object_print_info,
	.pin = drm_gem_shmem_object_pin,
	.unpin = drm_gem_shmem_object_unpin,
	.get_sg_table = drm_gem_shmem_object_get_sg_table,
	.vmap = drm_gem_shmem_object_vmap,
	.vunmap = drm_gem_shmem_object_vunmap,
	.mmap = pvrsgx_gem_mmap,
	.status = pvrsgx_gem_status,
	.rss = pvrsgx_gem_rss,
	.vm_ops = &drm_gem_shmem_vm_ops,
};

struct drm_gem_object *pvrsgx_gem_create_object(struct drm_device *drm, size_t size)
{
	struct pvrsgx_bo *bo = kzalloc_obj(*bo);

	if (!bo)
		return ERR_PTR(-ENOMEM);
	bo->base.base.funcs = &pvrsgx_gem_funcs;
	/* The GPU doesn't snoop the CPU caches. */
	bo->base.map_wc = true;
	return &bo->base.base;
}

int pvrsgx_ioctl_create_bo(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_powervr_sgx_ioctl_create_bo_args *args = data;
	struct drm_gem_shmem_object *shmem;
	struct address_space *m;
	int err;

	if (args->_padding_c || (args->flags & ~PVRSGX_BO_FLAGS_KNOWN) ||
	    !args->size || !PAGE_ALIGNED(args->size) || args->size > PVRSGX_BO_MAX_SIZE)
		return -EINVAL;
	if ((args->flags & DRM_POWERVR_SGX_BO_CODE) &&
	    (args->flags & DRM_POWERVR_SGX_BO_ALLOW_CPU_ACCESS))
		return -EINVAL;
	if ((args->flags & DRM_POWERVR_SGX_BO_CODE) && (args->flags & DRM_POWERVR_SGX_BO_CONTIGUOUS))
		return -EINVAL;

	shmem = drm_gem_shmem_create(drm, args->size);
	if (IS_ERR(shmem))
		return PTR_ERR(shmem);
	to_pvrsgx_bo(&shmem->base)->flags = args->flags;
	if (args->flags & DRM_POWERVR_SGX_BO_CONTIGUOUS) {
		err = pvrsgx_bo_contiguous(drm, shmem);
		if (!err)
			goto handle;
		/* A request, not a reason to fail: the object is shmem, not scanned out. */
		drm_warn_ratelimited(drm, "no contiguous memory for a %zu KiB buffer (%d): shmem, which the display can't scan out\n",
				     shmem->base.size / SZ_1K, err);
		to_pvrsgx_bo(&shmem->base)->flags &= ~DRM_POWERVR_SGX_BO_CONTIGUOUS;
	}
	/* Pages the GPU can address; shmem's RETRY_MAYFAIL and NOWARN stay. */
	m = shmem->base.filp->f_mapping;
	mapping_set_gfp_mask(m, (mapping_gfp_mask(m) & ~__GFP_HIGHMEM) | __GFP_DMA32);
	/*
	 * Without x86's write-combined linear map the zeroing's lines stay dirty:
	 * clean them now, before any write through a write-combined mapping.
	 */
	if (!IS_ENABLED(CONFIG_X86)) {
		struct sg_table *sgt = drm_gem_shmem_get_pages_sgt(shmem);

		if (IS_ERR(sgt)) {
			drm_gem_object_put(&shmem->base);
			return PTR_ERR(sgt);
		}
		/* The pages exist now: clear them before any job can read them. */
		err = pvrsgx_bo_zero(drm->dev, sgt);
		if (err) {
			drm_gem_object_put(&shmem->base);
			return err;
		}
	}

handle:
	err = drm_gem_handle_create(file, &shmem->base, &args->handle);
	drm_gem_object_put(&shmem->base);
	return err;
}

int pvrsgx_ioctl_get_bo_mmap_offset(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_powervr_sgx_ioctl_get_bo_mmap_offset_args *args = data;
	struct drm_gem_object *obj;
	int err;

	if (args->_padding_4)
		return -EINVAL;

	obj = drm_gem_object_lookup(file, args->handle);
	if (!obj)
		return -ENOENT;
	if (!(to_pvrsgx_bo(obj)->flags & DRM_POWERVR_SGX_BO_ALLOW_CPU_ACCESS)) {
		err = -EINVAL;
		goto out;
	}
	err = drm_gem_create_mmap_offset(obj);
	if (!err)
		args->offset = drm_vma_node_offset_addr(&obj->vma_node);
out:
	drm_gem_object_put(obj);
	return err;
}

#if IS_ENABLED(CONFIG_DRM_POWERVR_SGX_KUNIT_TEST)
#include "tests/pvrsgx_gem_test.c"
#endif
