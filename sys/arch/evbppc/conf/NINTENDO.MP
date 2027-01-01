# $NetBSD: NINTENDO.MP,v 1.2 2027/01/01 19:19:44 jmcneill Exp $
#
# Nintendo Wii U
#

include 	"arch/evbppc/conf/NINTENDO"

# SMP options
options 	MULTIPROCESSOR

# Enable Espresso specific workarounds
options 	PPC_IBMESPRESSO

# The workaround for Espresso's stwcx. errata is not compatible with
# PaX MPROTECT.
no options 	PAX_MPROTECT

# GPU support
options 	GX2_VRAM_MB=256
gxpci0		at mainbus0
pci0		at gxpci0
radeon*		at pci? dev ? function ?
radeondrmkmsfb*	at radeonfbbus?
