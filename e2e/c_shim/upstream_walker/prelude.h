/* Force-included before the walker's own sources so they compile for the host
 * with the H8/300H compiler's data model: int is 16 bits (so `uint`, which the
 * walker defines as the compiler's int, is too) and no object is aligned past
 * two bytes. Byte order stays the host's; see upstream_walker.c. */
#ifndef UPSTREAM_WALKER_PRELUDE_H
#define UPSTREAM_WALKER_PRELUDE_H
#include <limits.h>
#include <stdint.h>
#include <string.h>
#define PW_TYPES_H
typedef uint8_t u8;
typedef int8_t s8;
typedef uint16_t u16;
typedef int16_t s16;
typedef uint32_t u32;
typedef int32_t s32;
typedef volatile u8 vu8;
typedef volatile u16 vu16;
typedef volatile u32 vu32;
typedef unsigned short uint;
#pragma pack(2)
/* The walker's registers, which its sources reach through hardware.h only
 * when built for the H8. */
#include "startup/iodefine.h"
#endif
