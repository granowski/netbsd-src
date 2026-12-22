/*	$NetBSD$	*/

#ifndef _HOSTSTUB_SYS_UUID_H_
#define _HOSTSTUB_SYS_UUID_H_

#include <stdint.h>

struct uuid {
	uint32_t	time_low;
	uint16_t	time_mid;
	uint16_t	time_hi_and_version;
	uint8_t		clock_seq_hi_and_reserved;
	uint8_t		clock_seq_low;
	uint8_t		node[6];
};

#endif
