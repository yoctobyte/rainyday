# Rainyday: a rump component for NetBSD's re (NetBSD has none), as its libpci_if_wm

RUMPTOP=${TOPRUMP}

.PATH:	${RUMPTOP}/../dev/pci ${RUMPTOP}/../dev/ic

LIB=	rumpdev_pci_if_re
COMMENT=RealTek 8139C+/8169/8168/8101 driver

IOCONF=	PCI_IF_RE.ioconf
RUMP_COMPONENT=ioconf

SRCS+=	if_re_pci.c rtl8169.c rtl81x9.c

CPPFLAGS+= -I${RUMPTOP}/librump/rumpkern

.include "${RUMPTOP}/Makefile.rump"
.include <bsd.lib.mk>
.include <bsd.klinks.mk>
