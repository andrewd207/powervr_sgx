// SPDX-License-Identifier: GPL-2.0-only
/* Copyright © 2026 Joseph Telaak */

/*
 * An SGX on a device tree SoC (Documentation/devicetree/bindings/gpu/
 * img,powervr-sgx.yaml). On TI parts the GPU node has no clocks or power
 * domain of its own: its ti-sysc parent module enables both, and applies the
 * SGX interrupt quirk, when the GPU device is runtime-resumed. Every register
 * access happens with the parent held awake.
 *
 * On the Allwinner A31 the GPU node has its own clocks, reset and power
 * domain. Its SGX544MP2 is not a core this driver can run: it is powered,
 * identified and refused (docs/porting/cores/sgx544-a31.md).
 */

#include <linux/bitfield.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
#include <linux/reset.h>
#include <linux/sizes.h>

#include "pvrsgx_device.h"
#include "pvrsgx_drv.h"
#include "pvrsgx_fw.h"
#include "pvrsgx_pm.h"

/*
 * Bring-up (SGX530, default off): start the kernel data heap here instead of
 * the layout's, inside its range, to see whether an address the 3D reads
 * moves with it.
 */
static unsigned int probe_kdata_base;
module_param(probe_kdata_base, uint, 0444);
MODULE_PARM_DESC(probe_kdata_base, "Bring-up (SGX530): kernel data heap base, 64 KiB aligned (default 0: the layout's)");

static void probe_heaps(struct pvrsgx_device *sdev)
{
	const struct pvrsgx_va_range *kd = &sdev->family->heaps->kernel_data;

	if (!probe_kdata_base || sdev->family->core != 530)
		return;
	if (probe_kdata_base & (SZ_64K - 1) || probe_kdata_base < kd->base ||
	    probe_kdata_base + SZ_1M > kd->end) {
		dev_warn(sdev->base.dev, "probe: kernel data base 0x%08x refused\n",
			 probe_kdata_base);
		return;
	}
	sdev->heaps_probe = *sdev->family->heaps;
	sdev->heaps_probe.kernel_data.base = probe_kdata_base;
	sdev->heaps = &sdev->heaps_probe;
	dev_warn(sdev->base.dev, "probe: kernel data heap at 0x%08x\n", probe_kdata_base);
}

struct pvrsgx_of_soc {
	unsigned int core;
	int (*probe)(struct platform_device *pdev, const struct pvrsgx_of_soc *soc);
};

/*
 * SGX544MP2 registers, from docs/porting/cores/sgx544-a31.md: the per-core ID
 * registers sit at the SGX544's offsets, the master registers from 0x4000.
 */
#define SGX544_CR_CORE_ID			0x0020
#define SGX544_CR_CORE_REVISION			0x0024
#define SGX544_CR_MASTER_CORE_ID		0x4010
#define   SGX544_CR_MASTER_CORE_ID_CORES	GENMASK(11, 8)
#define SGX544_CR_MASTER_CORE_REVISION		0x4014

/*
 * "The MP register window": 64 KiB of 16 KiB banks, bank 0, the master at
 * 0x4000 and core i at (i + 2) * 0x4000.
 */
#define SGX544_MP_WINDOW_SIZE			SZ_64K
#define SGX544_MP_BANK_SIZE			SZ_16K
#define SGX544_MP_CORE_BANK(i)			(((i) + 2) * SGX544_MP_BANK_SIZE)
#define SGX544_MP_MAX_CORES			2

/*
 * "Core clocks before the first core access": after power-up the cores'
 * clocks are off and any read of bank 0 or a core bank hangs the bus. These
 * three master-bank writes, in this order, switch them on. Their fields are
 * not known.
 */
#define SGX544_CR_MASTER_CORE			0x4000	/* reads 0x3 after power-up */
#define   SGX544_MASTER_CORE_CLOCKS_ON		0x00000001
#define SGX544_CR_MASTER_CLK_CTRL_4020		0x4020	/* core clock control 0x4020 */
#define   SGX544_MASTER_CLK_CTRL_4020_ON	0x000002aa
#define SGX544_CR_MASTER_CLK_CTRL_4004		0x4004	/* core clock control 0x4004 */
#define   SGX544_MASTER_CLK_CTRL_4004_ON	0x0000000a

/* The DDK's wait between clearing the R_PRCM GPU gate and the reset. */
#define SUN6I_GPU_POWER_UP_US			2000

/* In the order the A31's DDK enables them; disabled in reverse. */
static const char * const sun6i_gpu_clks[] = { "hyd", "core", "sys", "mem" };
#define SUN6I_GPU_CLK_CORE			1

static int pvrsgx_of_probe_sun6i(struct platform_device *pdev,
				 const struct pvrsgx_of_soc *soc)
{
	struct clk_bulk_data *clks;
	struct device *dev = &pdev->dev;
	struct reset_control *rst;
	struct resource *res;
	void __iomem *regs;
	unsigned int i, cores;
	u32 id, rev, cid, crev;
	int err;

	regs = devm_platform_get_and_ioremap_resource(pdev, 0, &res);
	if (IS_ERR(regs))
		return PTR_ERR(regs);
	/* The whole MP window, core banks included. */
	if (resource_size(res) < SGX544_MP_WINDOW_SIZE)
		return -ENODEV;

	/*
	 * devm: the bulk-put reads this array at unbind or when probe fails,
	 * so it must outlive probe.
	 */
	clks = devm_kcalloc(dev, ARRAY_SIZE(sun6i_gpu_clks), sizeof(*clks), GFP_KERNEL);
	if (!clks)
		return -ENOMEM;
	for (i = 0; i < ARRAY_SIZE(sun6i_gpu_clks); i++)
		clks[i].id = sun6i_gpu_clks[i];
	err = devm_clk_bulk_get(dev, ARRAY_SIZE(sun6i_gpu_clks), clks);
	if (err)
		return dev_err_probe(dev, err, "getting the clocks\n");
	rst = devm_reset_control_get_exclusive(dev, NULL);
	if (IS_ERR(rst))
		return dev_err_probe(dev, PTR_ERR(rst), "getting the reset\n");

	/* The power domain: runtime resume clears the R_PRCM GPU gate. */
	err = devm_pm_runtime_enable(dev);
	if (err)
		return err;
	err = pm_runtime_resume_and_get(dev);
	if (err)
		return dev_err_probe(dev, err, "powering the GPU domain\n");
	fsleep(SUN6I_GPU_POWER_UP_US);

	err = reset_control_deassert(rst);
	if (err)
		goto out_power;
	err = clk_bulk_prepare_enable(ARRAY_SIZE(sun6i_gpu_clks), clks);
	if (err)
		goto out_reset;

	/* Only the master bank answers until the cores' clocks are on. */
	id = readl(regs + SGX544_CR_MASTER_CORE_ID);
	rev = readl(regs + SGX544_CR_MASTER_CORE_REVISION);
	cores = FIELD_GET(SGX544_CR_MASTER_CORE_ID_CORES, id);
	dev_info(dev, "SGX master core id 0x%08x revision 0x%08x (%u cores, %lu MHz)\n",
		 id, rev, cores, clk_get_rate(clks[SUN6I_GPU_CLK_CORE].clk) / 1000000);
	if (cores > SGX544_MP_MAX_CORES) {
		dev_warn(dev, "%u cores reported; reading the first %u\n",
			 cores, SGX544_MP_MAX_CORES);
		cores = SGX544_MP_MAX_CORES;
	}

	writel(SGX544_MASTER_CORE_CLOCKS_ON, regs + SGX544_CR_MASTER_CORE);
	writel(SGX544_MASTER_CLK_CTRL_4020_ON, regs + SGX544_CR_MASTER_CLK_CTRL_4020);
	writel(SGX544_MASTER_CLK_CTRL_4004_ON, regs + SGX544_CR_MASTER_CLK_CTRL_4004);

	id = readl(regs + SGX544_CR_CORE_ID);
	rev = readl(regs + SGX544_CR_CORE_REVISION);
	dev_info(dev, "SGX core id 0x%08x revision 0x%08x (SGX%u)\n", id, rev, soc->core);
	for (i = 0; i < cores; i++) {
		cid = readl(regs + SGX544_MP_CORE_BANK(i) + SGX544_CR_CORE_ID);
		crev = readl(regs + SGX544_MP_CORE_BANK(i) + SGX544_CR_CORE_REVISION);
		dev_info(dev, "SGX core %u id 0x%08x revision 0x%08x\n", i, cid, crev);
		if (cid != id || crev != rev)
			dev_warn(dev, "SGX core %u differs from bank 0\n", i);
	}
	dev_info(dev, "this driver can't run an SGX%u yet; not touching it further\n",
		 soc->core);

	clk_bulk_disable_unprepare(ARRAY_SIZE(sun6i_gpu_clks), clks);
out_reset:
	reset_control_assert(rst);
out_power:
	pm_runtime_put_sync(dev);
	return err ?: -ENODEV;
}

static int pvrsgx_of_probe_ti(struct platform_device *pdev,
			      const struct pvrsgx_of_soc *soc)
{
	struct device *dev = &pdev->dev;
	struct pvrsgx_device *sdev;
	struct resource *res, win;
	int err, irq;

	/* Clocks and resets on the GPU node itself (non-TI parts) aren't handled yet. */
	if (of_property_present(dev->of_node, "clocks") ||
	    of_property_present(dev->of_node, "resets")) {
		dev_err(dev, "GPU node with its own clocks or resets; not touching it\n");
		return -ENODEV;
	}
	if (!dev->parent || !pm_runtime_enabled(dev->parent)) {
		dev_err(dev, "no runtime-PM parent to clock the GPU; not touching it\n");
		return -ENODEV;
	}

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res || resource_size(res) < PVRSGX_REGS_MIN)
		return -ENODEV;
	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;

	err = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (err)
		return err;
	dma_set_max_seg_size(dev, UINT_MAX);

	sdev = pvrsgx_alloc(dev);
	if (IS_ERR(sdev))
		return PTR_ERR(sdev);
	sdev->family = pvrsgx_core_family_get(soc->core);
	if (sdev->family)
		probe_heaps(sdev);
	sdev->irq = irq;
	platform_set_drvdata(pdev, sdev);

	/* Map only the registers: nothing past them is named (OMAP3 maps 32 MiB). */
	win = DEFINE_RES_MEM_NAMED(res->start, PVRSGX_REGS_MIN, PVRSGX_DRIVER_NAME);
	sdev->regs = devm_ioremap_resource(dev, &win);
	if (IS_ERR(sdev->regs))
		return PTR_ERR(sdev->regs);

	/* The module is clocked only while its parent is awake. */
	err = pm_runtime_resume_and_get(dev->parent);
	if (err)
		return err;
	err = pvrsgx_probe_common(sdev);
	pm_runtime_put(dev->parent);
	return err;
}

static int pvrsgx_of_probe(struct platform_device *pdev)
{
	const struct pvrsgx_of_soc *soc = device_get_match_data(&pdev->dev);

	return soc->probe(pdev, soc);
}

static void pvrsgx_of_remove(struct platform_device *pdev)
{
	pvrsgx_remove_common(platform_get_drvdata(pdev));
}

static void pvrsgx_of_shutdown(struct platform_device *pdev)
{
	pvrsgx_shutdown_common(platform_get_drvdata(pdev));
}

/* The GPU node sits in a ti-sysc module, which clocks and powers it. */
static const struct pvrsgx_of_soc pvrsgx_of_ti_sgx530 = {
	.core = 530,
	.probe = pvrsgx_of_probe_ti,
};

static const struct pvrsgx_of_soc pvrsgx_of_sun6i_a31 = {
	.core = 544,
	.probe = pvrsgx_of_probe_sun6i,
};

static const struct of_device_id pvrsgx_of_ids[] = {
	{ .compatible = "allwinner,sun6i-a31-gpu", .data = &pvrsgx_of_sun6i_a31 },
	{ .compatible = "img,powervr-sgx530", .data = &pvrsgx_of_ti_sgx530 },
	{ }
};
MODULE_DEVICE_TABLE(of, pvrsgx_of_ids);

static struct platform_driver pvrsgx_of_driver = {
	.probe = pvrsgx_of_probe,
	.remove = pvrsgx_of_remove,
	.shutdown = pvrsgx_of_shutdown,
	.driver = {
		.name = PVRSGX_DRIVER_NAME,
		.of_match_table = pvrsgx_of_ids,
		.pm = pm_ptr(&pvrsgx_pm_ops),
	},
};

int pvrsgx_of_register(void)
{
	return platform_driver_register(&pvrsgx_of_driver);
}

void pvrsgx_of_unregister(void)
{
	platform_driver_unregister(&pvrsgx_of_driver);
}
