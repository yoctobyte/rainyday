# Rainyday: a rump component for NetBSD's rge (NetBSD has none), as its libpci_if_wm

RUMPTOP=${TOPRUMP}

.PATH:	${RUMPTOP}/../dev/pci 

LIB=	rumpdev_pci_if_rge
COMMENT=RealTek 8125 2.5GbE driver

IOCONF=	PCI_IF_RGE.ioconf
# (no RUMP_COMPONENT: the driver is a module and registers itself)

SRCS+=	if_rge.c

CPPFLAGS+= -I${RUMPTOP}/librump/rumpkern

.include "${RUMPTOP}/Makefile.rump"
.include <bsd.lib.mk>
.include <bsd.klinks.mk>
