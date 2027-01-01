/*	$NetBSD: radeon_latte.c,v 1.1 2027/01/01 19:19:01 jmcneill Exp $	*/

/*
 * Copyright 2008 Advanced Micro Devices, Inc.
 * Copyright 2008 Red Hat Inc.
 * Copyright 2009 Jerome Glisse.
 * Copyright 2026 Jared McNeill.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 *
 * Authors: Dave Airlie
 *          Alex Deucher
 *          Jerome Glisse
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD: radeon_latte.c,v 1.1 2027/01/01 19:19:01 jmcneill Exp $");

#include <linux/firmware.h>
#include <linux/pci.h>
#include <linux/slab.h>

#include <drm/drm_device.h>
#include <drm/radeon_drm.h>

#include "atom.h"
#include "avivod.h"
#include "radeon.h"
#include "radeon_asic.h"
#include "radeon_audio.h"
#include "radeon_ucode.h"
#include "rv770d.h"

static void latte_gpu_init(struct radeon_device *rdev);

/*
 * Core functions
 */
static void latte_gpu_init(struct radeon_device *rdev)
{
	u32 gb_tiling_config;
	u32 cc_gc_shader_pipe_config;
	u32 tmp;
	int i;

	/* setup chip specs */
	rdev->config.rv770.max_pipes = 2;
	rdev->config.rv770.max_simds = 4;
	rdev->config.rv770.max_gprs = 256;
	rdev->config.rv770.max_threads = 192;
	rdev->config.rv770.max_stack_entries = 256;
	rdev->config.rv770.max_hw_contexts = 4;
	rdev->config.rv770.max_gs_threads = 8 * 2;
	rdev->config.rv770.sx_max_export_size = 128;
	rdev->config.rv770.sx_max_export_pos_size = 16;
	rdev->config.rv770.sx_max_export_smx_size = 112;
	rdev->config.rv770.sq_num_cf_insts = 1;

	rdev->config.rv770.sx_num_of_sets = 7;
	rdev->config.rv770.sc_prim_fifo_size = 0x40;
	rdev->config.rv770.sc_hiz_tile_fifo_size = 0x30;
	rdev->config.rv770.sc_earlyz_tile_fifo_fize = 0x130;

	/* setup tiling, simd, pipe config */
	gb_tiling_config = RREG32(GB_TILING_CONFIG);
	cc_gc_shader_pipe_config = RREG32(CC_GC_SHADER_PIPE_CONFIG) & 0xffffff00;

	tmp = r600_count_pipe_bits((cc_gc_shader_pipe_config >> 16) & R7XX_MAX_SIMDS_MASK);
	rdev->config.rv770.active_simds = tmp >= rdev->config.rv770.max_simds ?
	    rdev->config.rv770.max_simds : rdev->config.rv770.max_simds - tmp;
	rdev->config.rv770.tile_config = gb_tiling_config;
	rdev->config.rv770.max_tile_pipes = 1 << ((gb_tiling_config >> 1) & 7);
	rdev->config.rv770.tiling_npipes = rdev->config.rv770.max_tile_pipes;
	rdev->config.rv770.tiling_nbanks = 4 << ((gb_tiling_config >> 4) & 3);
	rdev->config.rv770.tiling_group_size = ((gb_tiling_config & 0xc0) == 0) ? 256 : 512;
	rdev->config.rv770.backend_map = (gb_tiling_config >> 16) & 0xff;

	tmp = 0;
	for (i = 0; i < rdev->config.rv770.max_tile_pipes; i++)
		tmp |= 1U << ((rdev->config.rv770.backend_map >> (2 * i)) & 3);
	rdev->config.rv770.max_backends = r600_count_pipe_bits(tmp);
}

static int latte_mc_init(struct radeon_device *rdev)
{
	/* Get VRAM informations */
	rdev->mc.vram_is_ddr = true;
	rdev->mc.vram_width = 64;
	/* Could aper size report 0 ? */
	rdev->mc.aper_base = pci_resource_start(rdev->pdev, 0);
	rdev->mc.aper_size = pci_resource_len(rdev->pdev, 0);
	/* Setup GPU memory space */
	rdev->mc.mc_vram_size = rdev->mc.aper_size;
	rdev->mc.real_vram_size = rdev->mc.aper_size;
	rdev->mc.visible_vram_size = rdev->mc.aper_size;
	radeon_vram_location(rdev, &rdev->mc, rdev->mc.aper_base);
	/* Needed for xf86-video-radeon */
	rdev->mc.gtt_size = rdev->mc.aper_size / 4;
	rdev->mc.gtt_base_align = 0;
	radeon_gtt_location(rdev, &rdev->mc);
	radeon_update_bandwidth_info(rdev);

	return 0;
}

static int latte_startup(struct radeon_device *rdev)
{
	struct radeon_ring *ring;
	int r;

	/* scratch needs to be initialized before MC */
	r = r600_vram_scratch_init(rdev);
	if (r)
		return r;

	latte_gpu_init(rdev);

	/* allocate wb buffer */
	r = radeon_wb_init(rdev);
	if (r)
		return r;

	r = radeon_fence_driver_start_ring(rdev, RADEON_RING_TYPE_GFX_INDEX);
	if (r) {
		dev_err(rdev->dev, "failed initializing CP fences (%d).\n", r);
		return r;
	}

	r = radeon_fence_driver_start_ring(rdev, R600_RING_TYPE_DMA_INDEX);
	if (r) {
		dev_err(rdev->dev, "failed initializing DMA fences (%d).\n", r);
		return r;
	}

#ifdef notyet
	rv770_uvd_start(rdev);
#endif

	/* Enable IRQ */
	if (!rdev->irq.installed) {
		r = radeon_irq_kms_init(rdev);
		if (r)
			return r;
	}

	r = r600_irq_init(rdev);
	if (r) {
		DRM_ERROR("radeon: IH init failed (%d).\n", r);
		radeon_irq_kms_fini(rdev);
		return r;
	}
	r600_irq_set(rdev);

	ring = &rdev->ring[RADEON_RING_TYPE_GFX_INDEX];
	r = radeon_ring_init(rdev, ring, ring->ring_size, RADEON_WB_CP_RPTR_OFFSET,
			     RADEON_CP_PACKET2);
	if (r)
		return r;

	ring = &rdev->ring[R600_RING_TYPE_DMA_INDEX];
	r = radeon_ring_init(rdev, ring, ring->ring_size, R600_WB_DMA_RPTR_OFFSET,
			     DMA_PACKET(DMA_PACKET_NOP, 0, 0, 0));
	if (r)
		return r;

	r = r600_cp_resume(rdev);
	if (r)
		return r;

	r = r600_dma_resume(rdev);
	if (r)
		return r;

#ifdef notyet
	rv770_uvd_resume(rdev);
#endif

	r = radeon_ib_pool_init(rdev);
	if (r) {
		dev_err(rdev->dev, "IB initialization failed (%d).\n", r);
		return r;
	}

	return 0;
}

int latte_resume(struct radeon_device *rdev)
{
	int r;

	/* Do not reset GPU before posting, on rv770 hw unlike on r500 hw,
	 * posting will perform necessary task to bring back GPU into good
	 * shape.
	 */
	/* post card */
	if (rdev->pm.pm_method == PM_METHOD_DPM)
		radeon_pm_resume(rdev);

	rdev->accel_working = true;
	r = latte_startup(rdev);
	if (r) {
		DRM_ERROR("r600 startup failed on resume\n");
		rdev->accel_working = false;
		return r;
	}

	return r;

}

int latte_suspend(struct radeon_device *rdev)
{
	radeon_pm_suspend(rdev);
	if (rdev->has_uvd) {
		uvd_v1_0_fini(rdev);
		radeon_uvd_suspend(rdev);
	}
	r700_cp_stop(rdev);
	r600_dma_stop(rdev);
	r600_irq_suspend(rdev);
	radeon_wb_disable(rdev);

	return 0;
}

int latte_asic_reset(struct radeon_device *rdev, bool hard)
{
	DRM_ERROR("latte asic reset TODO\n");
	return 0;
}

void latte_gart_tlb_flush(struct radeon_device *rdev)
{
	DRM_ERROR("latte gart tlb flush TODO\n");
}

uint64_t latte_gart_get_page_entry(uint64_t addr, uint32_t flags)
{
	DRM_ERROR("latte gart get page entry TODO\n");
	return addr;
}

void latte_gart_set_page(struct radeon_device *rdev, unsigned i,
			 uint64_t entry)
{
	DRM_ERROR("latte gart set page TODO\n");
}

void latte_set_clock_gating(struct radeon_device *rdev, int enable)
{
	DRM_ERROR("latte set clock gating TODO\n");
}

uint32_t latte_get_engine_clock(struct radeon_device *rdev)
{
	return 55000;	/* 550 MHz GPU */
}

void latte_set_engine_clock(struct radeon_device *rdev, uint32_t eng_clock)
{
	if (eng_clock != 55000) {
		DRM_ERROR("latte set engine clock %u != 55000\n", eng_clock);
	}
}

uint32_t latte_get_memory_clock(struct radeon_device *rdev)
{
	return 80000;	/* 800MHz DDR */
}

void latte_set_memory_clock(struct radeon_device *rdev, uint32_t mem_clock)
{
	if (mem_clock != 80000) {
		DRM_ERROR("latte set memory clock %u != 80000\n", mem_clock);
	}
}

void latte_pm_misc(struct radeon_device *rdev)
{
}

static int latte_init_microcode(struct radeon_device *rdev)
{
	const char *fw_name = "radeon/R700_rlc.bin";
	size_t rlc_req_size = R700_RLC_UCODE_SIZE * 4;
	int err;

	if (rdev->rlc_fw != NULL)
		return 0;

	DRM_INFO("Loading LATTE Microcode\n");

	err = request_firmware(&rdev->rlc_fw, fw_name, rdev->dev);
	if (err) {
		if (err != -EINVAL)
			pr_err("latte_rlc: Failed to load firmware \"%s\"\n",
			       fw_name);
		return err;
	}
	if (rdev->rlc_fw->size != rlc_req_size) {
		pr_err("latte_rlc: Bogus length %zu in firmware \"%s\"\n",
		       rdev->rlc_fw->size, fw_name);
		release_firmware(rdev->rlc_fw);
		rdev->rlc_fw = NULL;
		return -EINVAL;
	}

	return 0;
}

/* Plan is to move initialization in that function and use
 * helper function so that radeon_device_init pretty much
 * do nothing more than calling asic specific function. This
 * should also allow to remove a bunch of callback function
 * like vram_info.
 */
int latte_init(struct radeon_device *rdev)
{
	int r;

	/* Initialize scratch registers */
	r600_scratch_init(rdev);
	/* Initialize surface registers */
	radeon_surface_init(rdev);
	/* Fence driver */
	r = radeon_fence_driver_init(rdev);
	if (r)
		return r;
	r = latte_mc_init(rdev);
	if (r)
		return r;
	/* Memory manager */
	r = radeon_bo_init(rdev);
	if (r)
		return r;

	if (!rdev->rlc_fw) {
		r = latte_init_microcode(rdev);
		if (r) {
			DRM_ERROR("Failed to load firmware!\n");
			return r;
		}
	}

#ifdef notyet
	/* Initialize power management */
	radeon_pm_init(rdev);
#endif

	rdev->ring[RADEON_RING_TYPE_GFX_INDEX].ring_obj = NULL;
	r600_ring_init(rdev, &rdev->ring[RADEON_RING_TYPE_GFX_INDEX], 1024 * 1024);

	rdev->ring[R600_RING_TYPE_DMA_INDEX].ring_obj = NULL;
	r600_ring_init(rdev, &rdev->ring[R600_RING_TYPE_DMA_INDEX], 64 * 1024);

#ifdef notyet
	latte_uvd_init(rdev);
#endif

	rdev->ih.ring_obj = NULL;
	r600_ih_ring_init(rdev, 64 * 1024);

	rdev->clock.spll.reference_freq = 2700;
	rdev->clock.mpll.reference_freq = 2700;

	rdev->accel_working = true;
	r = latte_startup(rdev);

	if (r) {
		dev_err(rdev->dev, "disabling GPU acceleration\n");
		r700_cp_fini(rdev);
		r600_dma_fini(rdev);
		r600_irq_fini(rdev);
		radeon_wb_fini(rdev);
		radeon_ib_pool_fini(rdev);
		radeon_irq_kms_fini(rdev);
		rdev->accel_working = false;
	}

	return 0;
}

void latte_fini(struct radeon_device *rdev)
{
	radeon_pm_fini(rdev);
	r700_cp_fini(rdev);
	r600_dma_fini(rdev);
	r600_irq_fini(rdev);
	radeon_wb_fini(rdev);
	radeon_ib_pool_fini(rdev);
	radeon_irq_kms_fini(rdev);
	uvd_v1_0_fini(rdev);
	radeon_uvd_fini(rdev);
	r600_vram_scratch_fini(rdev);
	radeon_gem_fini(rdev);
	radeon_fence_driver_fini(rdev);
	radeon_bo_fini(rdev);
	kfree(rdev->bios);
	rdev->bios = NULL;
}
