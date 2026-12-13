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
 * domain. Its SGX544MP2 runs through the same path as every other core: the
 * open microkernel is loaded and started and the render node registered
 * (sgx544_bringup's default, docs/porting/cores/sgx544-a31.md). With
 * sgx544_bringup=1 it is instead brought up without a microkernel, its clocks,
 * reset and R_PRCM power gate switched with runtime PM, for the tests of the
 * bring-up plan's stages 2 to 4 through debugfs
 * (docs/porting/cores/sgx544-a31-plan.md); with 0 it is powered, identified and
 * refused, as a core this driver cannot run is.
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
 * The SGX544MP2's start mode (Allwinner A31). The default is the full path every
 * other core takes: the core is reset, the open microkernel loaded and started
 * and the render node registered. The other two are debug modes: 1 stops before
 * the microkernel, for the no-kernel bring-up tests through debugfs (the plan's
 * stages 2 to 4), and 0 identifies the core and refuses it, as the driver did
 * before it could run one.
 */
#define SGX544_BRINGUP_REFUSE			0
#define SGX544_BRINGUP_HW_ONLY			1
#define SGX544_BRINGUP_FULL			2
static unsigned int sgx544_bringup = SGX544_BRINGUP_FULL;
module_param(sgx544_bringup, uint, 0444);
MODULE_PARM_DESC(sgx544_bringup, "Bring-up (Allwinner A31): the SGX544MP2's start mode, 2 by default -- reset, the open microkernel (powervr_sgx/sgx544_ukernel.bin) loaded and started, the render node registered; 1 resets it and sets up its BIF and interrupt at every power-up with no microkernel, debugfs only; 0 identifies it and refuses it");

/*
 * The A31's GPU power gate, in R_PRCM (physical 0x01f01518): bit 0 set cuts
 * the GPU's power, clear powers it. No power-domain driver claims it
 * (docs/porting/cores/sgx544-a31.md, "What mainline lacks"), so this driver
 * switches it itself at power-up and power-down: with it set at unload, what
 * sits outside the core's reset -- the SLC above all -- goes with the GPU.
 */
#define SUN6I_R_PRCM_BASE			0x01f01400
#define SUN6I_R_PRCM_GPU_PWROFF			0x118
#define SUN6I_R_PRCM_GPU_PWROFF_GATE		BIT(0)

/* The DDK's wait between clearing the R_PRCM GPU gate and the reset. */
#define SUN6I_GPU_POWER_UP_US			2000

/*
 * The gate's bit alone, read-modify-write: the register's other bits belong to
 * other blocks. NULL when the SoC has no gate this driver maps.
 */
static void pvrsgx_soc_gate_set(void __iomem *gate)
{
	if (gate)
		writel(readl(gate) | SUN6I_R_PRCM_GPU_PWROFF_GATE, gate);
}

static void pvrsgx_soc_gate_clear(void __iomem *gate)
{
	if (gate)
		writel(readl(gate) & ~SUN6I_R_PRCM_GPU_PWROFF_GATE, gate);
}

/*
 * Unload (default 1): switch the GPU's clocks off, its reset on and its power
 * gate set at rmmod, after the microkernel has stopped, so the next insmod
 * powers a cold GPU up from the start instead of inheriting the last job's
 * state. A core whose power must stay on is loaded with power_off_on_unload=0.
 */
static unsigned int power_off_on_unload = 1;
module_param(power_off_on_unload, uint, 0444);
MODULE_PARM_DESC(power_off_on_unload, "Switch the GPU's clocks off, its reset on and its power gate set when the module unloads, so the next load starts from a cold GPU (default 1)");

/*
 * A GPU node's own clocks and reset (struct pvrsgx_device.soc), after its
 * power domain is up: the settle time, the reset deasserted, the clocks on in
 * their order. Nothing to do without them.
 */
int pvrsgx_of_power_on(struct pvrsgx_device *sdev)
{
	struct pvrsgx_soc_power *p = &sdev->soc;
	int err;

	if (!p->rst || p->on)
		return 0;
	/* The gate first: the GPU is unpowered until it is clear. */
	pvrsgx_soc_gate_clear(p->gate);
	fsleep(p->settle_us);
	err = reset_control_deassert(p->rst);
	if (err)
		return err;
	err = clk_bulk_prepare_enable(p->num_clks, p->clks);
	if (err) {
		reset_control_assert(p->rst);
		return err;
	}
	p->on = true;
	return 0;
}

/*
 * The clocks off, then the reset asserted, then the gate set: the GPU is
 * unpowered and nothing outside its reset survives. No node this driver binds
 * has a power domain of its own yet (docs/porting/cores/sgx544-a31.md, "What
 * mainline lacks"), so the GPU's supply stays up and what this clears is the
 * clocks, the reset and, where the SoC has one, the gate.
 */
void pvrsgx_of_power_off(struct pvrsgx_device *sdev)
{
	struct pvrsgx_soc_power *p = &sdev->soc;

	if (!p->on)
		return;
	clk_bulk_disable_unprepare(p->num_clks, p->clks);
	reset_control_assert(p->rst);
	pvrsgx_soc_gate_set(p->gate);
	p->on = false;
}

/* In the order the A31's DDK enables them; disabled in reverse. */
static const char * const sun6i_gpu_clks[] = { "hyd", "core", "sys", "mem" };
#define SUN6I_GPU_CLK_CORE			1

/*
 * The common probe, which identifies the core, resets it and sets up its BIF
 * and interrupt (struct pvrsgx_device.hw_only), or with sgx544_bringup's full
 * mode also starts the microkernel and stays awake (pvrsgx_power_init()). The
 * platform bus has the power domain on while the device probes; runtime PM then
 * switches it, the clocks and the reset, and every resume redoes the whole
 * power-up order.
 */
static int pvrsgx_of_bringup_sun6i(struct platform_device *pdev,
				   const struct pvrsgx_of_soc *soc, void __iomem *regs,
				   void __iomem *gate, struct clk_bulk_data *clks,
				   struct reset_control *rst)
{
	struct device *dev = &pdev->dev;
	struct pvrsgx_device *sdev;
	int err, irq;

	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;
	err = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (err)
		return err;
	dma_set_max_seg_size(dev, UINT_MAX);

	sdev = sgx544_bringup == SGX544_BRINGUP_HW_ONLY ? pvrsgx_alloc_hw_only(dev) :
							pvrsgx_alloc(dev);
	if (IS_ERR(sdev))
		return PTR_ERR(sdev);
	sdev->family = pvrsgx_core_family_get(soc->core);
	sdev->irq = irq;
	sdev->regs = regs;
	sdev->soc.clks = clks;
	sdev->soc.num_clks = ARRAY_SIZE(sun6i_gpu_clks);
	sdev->soc.rst = rst;
	sdev->soc.gate = gate;
	sdev->soc.settle_us = SUN6I_GPU_POWER_UP_US;
	platform_set_drvdata(pdev, sdev);

	err = pvrsgx_of_power_on(sdev);
	if (err)
		return dev_err_probe(dev, err, "switching the GPU clocks on\n");
	dev_info(dev, "SGX%u bring-up%s, %lu MHz\n", soc->core,
		 sgx544_bringup == SGX544_BRINGUP_HW_ONLY ? "" : " with the microkernel",
		 clk_get_rate(clks[SUN6I_GPU_CLK_CORE].clk) / 1000000);
	err = pvrsgx_probe_common(sdev);
	if (err)
		pvrsgx_of_power_off(sdev);
	return err;
}

static int pvrsgx_of_probe_sun6i(struct platform_device *pdev,
				 const struct pvrsgx_of_soc *soc)
{
	struct clk_bulk_data *clks;
	struct device *dev = &pdev->dev;
	struct reset_control *rst;
	struct resource *res;
	void __iomem *regs, *gate;
	unsigned int i, cores;
	u32 id, rev, cid, crev;
	int err;

	regs = devm_platform_get_and_ioremap_resource(pdev, 0, &res);
	if (IS_ERR(regs))
		return PTR_ERR(regs);
	/* The whole MP window, core banks included. */
	if (resource_size(res) < SGX544MP_WINDOW_SIZE)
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

	/*
	 * The GPU power gate: one register of R_PRCM, mapped by hand because no
	 * power-domain driver claims it. Without it the GPU stays powered across
	 * an unload and the next load inherits the last job's state.
	 */
	gate = devm_ioremap(dev, SUN6I_R_PRCM_BASE + SUN6I_R_PRCM_GPU_PWROFF, sizeof(u32));
	if (!gate)
		return dev_err_probe(dev, -ENOMEM, "mapping the GPU power gate\n");

	if (sgx544_bringup != SGX544_BRINGUP_REFUSE)
		return pvrsgx_of_bringup_sun6i(pdev, soc, regs, gate, clks, rst);

	/* The power domain: the gate below, then runtime PM. */
	err = devm_pm_runtime_enable(dev);
	if (err)
		return err;
	err = pm_runtime_resume_and_get(dev);
	if (err)
		return dev_err_probe(dev, err, "powering the GPU domain\n");
	pvrsgx_soc_gate_clear(gate);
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
	if (cores > SGX544MP_MAX_CORES) {
		dev_warn(dev, "%u cores reported; reading the first %u\n",
			 cores, SGX544MP_MAX_CORES);
		cores = SGX544MP_MAX_CORES;
	}

	writel(SGX544_MASTER_CORE_CLOCKS_ON, regs + SGX544_CR_MASTER_CORE);
	writel(SGX544_MASTER_CLKGATECTL_4020_ON, regs + SGX544_CR_MASTER_CLKGATECTL_4020);
	writel(SGX544_MASTER_CLKGATECTL_4004_ON, regs + SGX544_CR_MASTER_CLKGATECTL_4004);

	id = readl(regs + SGX544_CR_CORE_ID);
	rev = readl(regs + SGX544_CR_CORE_REVISION);
	dev_info(dev, "SGX core id 0x%08x revision 0x%08x (SGX%u)\n", id, rev, soc->core);
	for (i = 0; i < cores; i++) {
		cid = readl(regs + SGX544MP_CORE_BANK(i) + SGX544_CR_CORE_ID);
		crev = readl(regs + SGX544MP_CORE_BANK(i) + SGX544_CR_CORE_REVISION);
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

/*
 * Unload. pvrsgx_remove_common() has stopped the microkernel by now, so the
 * GPU's own clocks go off, its reset on and its power gate set
 * (power_off_on_unload), and the next load powers it up from the start instead
 * of inheriting the last job's state (docs/porting/cores/sgx544-a31.md,
 * "Stale state across jobs").
 */
static void pvrsgx_of_remove(struct platform_device *pdev)
{
	struct pvrsgx_device *sdev = platform_get_drvdata(pdev);

	if (!sdev)
		return;
	pvrsgx_remove_common(sdev);
	if (power_off_on_unload)
		pvrsgx_of_power_off(sdev);
	else
		dev_warn(&pdev->dev,
			 "GPU left clocked at unload (power_off_on_unload=0); the next load inherits its state\n");
}

static void pvrsgx_of_shutdown(struct platform_device *pdev)
{
	struct pvrsgx_device *sdev = platform_get_drvdata(pdev);

	pvrsgx_shutdown_common(sdev);
	if (sdev)
		pvrsgx_of_power_off(sdev);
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
