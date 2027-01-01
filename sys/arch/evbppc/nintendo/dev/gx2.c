/* $NetBSD: gx2.c,v 1.1 2027/01/01 16:36:18 jmcneill Exp $ */

/*-
 * Copyright (c) 2026 Jared McNeill <jmcneill@invisible.ca>
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
 * AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/*
 * Pseudo-PCI bus support for the Nintendo Wii U.
 *
 * This exposes a single PCI device that represents the GX2.
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD: gx2.c,v 1.1 2027/01/01 16:36:18 jmcneill Exp $");

#include <sys/param.h>
#include <sys/bus.h>
#include <sys/device.h>
#include <sys/systm.h>

#include <dev/pci/pcivar.h>
#include <dev/pci/pcireg.h>
#include <dev/pci/pciconf.h>

#include <machine/pci_machdep.h>

#include <machine/wii.h>
#include <machine/wiiu.h>

#include <powerpc/oea/bat.h>
#include <powerpc/oea/spr.h>
#include <powerpc/spr.h>

#include "mainbus.h"

#include "opt_nintendo.h"

#define GX2_MAGIC_TAG		0x57555056

#define GX2_PCI_VENDOR		0x1002
#define GX2_PCI_PRODUCT		0x9540
#define GX2_PCI_ID		(GX2_PCI_VENDOR | (GX2_PCI_PRODUCT << 16))

#define	GX2_PCI_SUBVENDOR	0x12e1
#define	GX2_PCI_SUBPRODUCT	0xcafe
#define	GX2_PCI_SUBID		(GX2_PCI_SUBVENDOR | (GX2_PCI_SUBPRODUCT << 16))

#define _REG(x)		[PCI_##x##_REG / 4]
#define _BAR(x)		[PCI_BAR##x / 4]
static uint32_t gx2_pci_conf[] = {
	_REG(ID)		= GX2_PCI_ID,
	_REG(COMMAND_STATUS)	= PCI_COMMAND_MEM_ENABLE |
				  PCI_COMMAND_MASTER_ENABLE,
	_REG(CLASS)		= PCI_CLASS_DISPLAY << PCI_CLASS_SHIFT,
	_REG(BHLC)		= PCI_HDRTYPE_DEVICE << PCI_HDRTYPE_SHIFT,
	_BAR(0)			= GX2_VRAM_START |
				  PCI_MAPREG_TYPE_MEM |
				  PCI_MAPREG_MEM_PREFETCHABLE_MASK,
	_BAR(2)			= WIIU_GX2_BASE |
				  PCI_MAPREG_TYPE_MEM,
	_REG(SUBSYS_ID)		= GX2_PCI_SUBID,
	
};
#undef _REG
#undef _BAR

static void
gx2_attach_hook(device_t parent, device_t self, struct pcibus_attach_args *pba)
{
}

static int
gx2_bus_maxdevs(void *v, int busno)
{
	return 1;
}

static pcitag_t
gx2_make_tag(void *v, int bus, int dev, int func)
{
	return (bus | dev | func) == 0 ? GX2_MAGIC_TAG : 0;
}

static pcireg_t
gx2_conf_read(void *v, pcitag_t tag, int reg)
{
	if (tag != GX2_MAGIC_TAG) {
		return -1;
	}

	if (reg / 4 >= __arraycount(gx2_pci_conf)) {
		return 0;
	}
	return gx2_pci_conf[reg / 4];
}

static void
gx2_conf_write(void *v, pcitag_t tag, int reg, pcireg_t val)
{
	if (tag != GX2_MAGIC_TAG) {
		return;
	}

	if (reg == PCI_COMMAND_STATUS_REG) {
		gx2_pci_conf[reg / 4] &= ~PCI_COMMAND_MASK;
		gx2_pci_conf[reg / 4] |= val & PCI_COMMAND_MASK;
	} else if (reg == PCI_BAR0) {
		gx2_pci_conf[reg / 4] &= ~PCI_MAPREG_MEM_ADDR_MASK;
		gx2_pci_conf[reg / 4] |= val & ~(GX2_VRAM_SIZE - 1);
	} else if (reg == PCI_BAR2) {
		gx2_pci_conf[reg / 4] &= ~PCI_MAPREG_MEM_ADDR_MASK;
		gx2_pci_conf[reg / 4] |= val & ~(WIIU_GX2_SIZE - 1);
	}
}

static int
gx2_intr_map(const struct pci_attach_args *pa, pci_intr_handle_t *ihp)
{
	*ihp = WIIU_PI_IRQ_GPU7;
	return 0;
}

static void *
gx2_intr_establish(void *v, pci_intr_handle_t ih, int ipl,
    int (*func)(void *), void *arg, const char *xname)
{
	return intr_establish_xname(WIIU_PI_IRQ_GPU7, IST_LEVEL, ipl,
	    func, arg, xname);
}

static void
gx2_decompose_tag(void *v, pcitag_t tag, int *bp, int *dp, int *fp)
{
	if (bp != NULL) {
		*bp = tag == GX2_MAGIC_TAG ? 0 : 255;
	}
	if (dp != NULL) {
		*dp = tag == GX2_MAGIC_TAG ? 0 : 31;
	}
	if (fp != NULL) {
		*fp = tag == GX2_MAGIC_TAG ? 0 : 7;
	}
}

static struct genppc_pci_chipset gx2_chipset = {
	.pc_conf_v = &gx2_chipset,
	.pc_attach_hook = gx2_attach_hook,
	.pc_bus_maxdevs = gx2_bus_maxdevs,
	.pc_make_tag = gx2_make_tag,
	.pc_conf_read = gx2_conf_read,
	.pc_conf_write = gx2_conf_write,

	.pc_intr_v = &gx2_chipset,
	.pc_intr_map = gx2_intr_map,
	.pc_intr_string = genppc_pci_intr_string,
	.pc_intr_evcnt = genppc_pci_intr_evcnt,
	.pc_intr_establish = gx2_intr_establish,
	.pc_intr_disestablish = genppc_pci_intr_disestablish,
	.pc_intr_setattr = genppc_pci_intr_setattr,
	.pc_intr_type = genppc_pci_intr_type,
	.pc_intr_alloc = genppc_pci_intr_alloc,
	.pc_intr_release = genppc_pci_intr_release,
	.pc_intx_alloc = genppc_pci_intx_alloc,

	.pc_msi_v = &gx2_chipset,
	GENPPC_PCI_MSI_INITIALIZER,

	.pc_msix_v = &gx2_chipset,
	GENPPC_PCI_MSIX_INITIALIZER,

	.pc_conf_interrupt = genppc_pci_conf_interrupt,
	.pc_decompose_tag = gx2_decompose_tag,
	.pc_conf_hook = genppc_pci_conf_hook,
};

static int
gx2_match(device_t parent, cfdata_t cf, void *aux)
{
	struct mainbus_attach_args *maa = aux;

	return wiiu_native && GX2_VRAM_SIZE != 0 &&
	    strcmp(maa->maa_name, "gxpci") == 0;
}

static void
gx2_attach(device_t parent, device_t self, void *aux)
{
	struct mainbus_attach_args *maa = aux;
	struct pcibus_attach_args pba;

	aprint_naive("\n");
	aprint_normal("\n");

	memset(&pba, 0, sizeof(pba));
	pba.pba_iot = NULL;
	pba.pba_memt = maa->maa_bst;
	pba.pba_dmat = maa->maa_dmat;
	pba.pba_dmat64 = NULL;
	pba.pba_pc = &gx2_chipset;
	pba.pba_flags = PCI_FLAGS_MEM_OKAY;
	pba.pba_bus = 0;
	pba.pba_bridgetag = NULL;
	config_found(self, &pba, NULL, CFARGS_NONE);
}

CFATTACH_DECL_NEW(gxpci, 0, gx2_match, gx2_attach, NULL, NULL);
