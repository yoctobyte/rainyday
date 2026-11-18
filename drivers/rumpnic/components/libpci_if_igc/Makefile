# Rainyday: a rump component for NetBSD's igc (NetBSD has none), as its libpci_if_wm

RUMPTOP=${TOPRUMP}

.PATH:	${RUMPTOP}/../dev/pci ${RUMPTOP}/../dev/pci/igc

LIB=	rumpdev_pci_if_igc
COMMENT=Intel I225/I226 2.5GbE driver

IOCONF=	PCI_IF_IGC.ioconf
# (no RUMP_COMPONENT: the driver is a module and registers itself)

SRCS+=	if_igc.c igc_api.c igc_base.c igc_i225.c igc_mac.c igc_nvm.c igc_phy.c

CPPFLAGS+= -I${RUMPTOP}/librump/rumpkern

.include "${RUMPTOP}/Makefile.rump"
.include <bsd.lib.mk>
.include <bsd.klinks.mk>
