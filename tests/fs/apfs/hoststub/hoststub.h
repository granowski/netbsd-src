/*	$NetBSD$	*/

/*
 * Stand-ins for the kernel facilities that apfs.h and the name helpers use,
 * so the real helper code can be compiled on a build host.
 */
#ifndef _APFS_HOSTSTUB_H_
#define _APFS_HOSTSTUB_H_

#include <sys/types.h>
#include <sys/queue.h>
#ifdef __APPLE__
#include <sys/endian.h>
#else
#include <endian.h>
#endif
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#ifndef __arraycount
#define __arraycount(a) (sizeof(a) / sizeof((a)[0]))
#endif
#ifndef __USE
#define __USE(x) ((void)(x))
#endif
#ifndef EILSEQ
#define EILSEQ 84
#endif

/* The mount structure of apfs.h is visible to kernel code only. */
#define _KERNEL 1

#define LOG_DEBUG 7
#define log(...) ((void)0)
#define KM_SLEEP 1
#define VFS_PROTOS(fsname)

typedef int kmutex_t;
typedef int kauth_cred_t;
struct buf;
struct mount;
struct vnode;
struct vnodeopv_desc;
struct genfs_node { int gn_dummy; };

static inline void *
kmem_zalloc(size_t size, int flags)
{
	void *p;

	(void)flags;
	/* The kernel asserts on a zero-size kmem request. */
	if (size == 0) {
		fprintf(stderr, "kmem_alloc(0): the kernel would panic\n");
		abort();
	}
	p = calloc(1, size);
	if (p == NULL)
		abort();
	return p;
}

static inline void
kmem_free(void *p, size_t size)
{
	if (size == 0) {
		fprintf(stderr, "kmem_free(size 0): the kernel would panic\n");
		abort();
	}
	free(p);
}

static inline void *
kmem_alloc(size_t size, int flags)
{
	return kmem_zalloc(size, flags);
}

#endif /* _APFS_HOSTSTUB_H_ */
