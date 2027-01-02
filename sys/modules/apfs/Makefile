#	$NetBSD$

.include "../Makefile.inc"

.PATH:	${S}/fs/apfs

KMOD=	apfs
SRCS=	apfs_vfsops.c apfs_vnops.c apfs_subr.c apfs_omap.c apfs_btree.c \
	apfs_name.c apfs_spaceman.c apfs_unicode.c

WARNS=	3

.include <bsd.kmodule.mk>
