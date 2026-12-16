/* SPDX-License-Identifier: MPL-2.0 */
/*
 * listing.h - which devices the Prefs program lists, and in what order.
 *
 * Portable: no operating-system calls, so the host tests run it
 * (tests/logic/words.c).
 */

#ifndef HARALD_PREFS_LISTING_H
#define HARALD_PREFS_LISTING_H

#include <exec/types.h>

/* What the list goes by. */
struct ListingDevice
{
    const char *name;      /* its name, "" when unknown */
    const char *address;   /* its address as text */
    ULONG       level;     /* how well it is received: 0 unknown, 1 weak, 2 good, 3 strong */
    BOOL        paired;    /* its key is stored */
    BOOL        connected; /* a connection to it is up or being made */
    BOOL        stale;     /* the last search that ran to its end did not hear it */
};

BOOL listing_shown(const struct ListingDevice *device, BOOL unnamed);
BOOL listing_before(const struct ListingDevice *first, const struct ListingDevice *second);
ULONG listing_order(const struct ListingDevice *const *devices, ULONG count, BOOL unnamed, UBYTE *order);

#endif /* HARALD_PREFS_LISTING_H */
