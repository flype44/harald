/* SPDX-License-Identifier: MPL-2.0 */
/*
 * listing.c - which devices the Prefs program lists, and in what order (prefs/listing.h).
 *
 * A device the user has to do with, paired or connected, is always listed
 * and comes first. Of the others, those a search no longer hears leave
 * the list, and those without a name are listed only on request: most are
 * beacons nobody can pair with. Within its group a device stands by its
 * signal's level, not its strength, so that the list keeps still while a
 * search runs and while a connected device's signal is read again.
 */

#include "prefs/listing.h"


#define LETTER_CASE 0x20u    /* what tells a small ASCII letter from its capital */

/* The groups of the list, in their order. */
enum ListingGroup : UBYTE
{
    GROUP_CONNECTED, /* connected devices */
    GROUP_PAIRED,    /* paired ones that are not */
    GROUP_OTHER,     /* the rest */
};

/**
 * listing_shown() - Tell whether a device is listed.
 * @device: the device
 * @unnamed: devices without a name are listed too
 *
 * Return: TRUE for a paired or connected device, and for one a search hears that has a name or need not.
 */
BOOL listing_shown(const struct ListingDevice *device, BOOL unnamed)
{
    if (device->paired || device->connected)
    {
        return TRUE;
    }

    return (BOOL)(!device->stale && (unnamed || device->name[0] != '\0'));
}

/**
 * listing_group() - The group a device is listed in.
 * @device: the device
 *
 * Return: an enum ListingGroup.
 */
static ULONG listing_group(const struct ListingDevice *device)
{
    if (device->connected)
    {
        return GROUP_CONNECTED;
    }

    return device->paired ? GROUP_PAIRED : GROUP_OTHER;
}

/**
 * listing_fold() - A character without its case.
 * @character: the character
 *
 * Return: the capital of an ASCII letter, else the character.
 */
static ULONG listing_fold(char character)
{
    ULONG value = (UBYTE)character;

    return value >= 'a' && value <= 'z' ? value - LETTER_CASE : value;
}

/**
 * listing_compare() - Compare two texts without regard to the case of ASCII letters.
 * @first: one text
 * @second: the other
 *
 * Return: below 0 when the first comes first, above 0 when the second does, 0 for equal texts.
 */
static LONG listing_compare(const char *first, const char *second)
{
    while (*first != '\0' && listing_fold(*first) == listing_fold(*second))
    {
        first++;
        second++;
    }

    return (LONG)listing_fold(*first) - (LONG)listing_fold(*second);
}

/**
 * listing_before() - Tell whether one device is listed before another.
 * @first: one device
 * @second: the other
 *
 * By group, then the better signal level, then named before unnamed,
 * then by name, then by address.
 *
 * Return: TRUE when the first comes first.
 */
BOOL listing_before(const struct ListingDevice *first, const struct ListingDevice *second)
{
    BOOL firstNamed = (BOOL)(first->name[0] != '\0');
    BOOL secondNamed = (BOOL)(second->name[0] != '\0');
    LONG names = listing_compare(first->name, second->name);

    if (listing_group(first) != listing_group(second))
    {
        return (BOOL)(listing_group(first) < listing_group(second));
    }
    if (first->level != second->level)
    {
        return (BOOL)(first->level > second->level);
    }
    if (firstNamed != secondNamed)
    {
        return firstNamed;
    }

    return (BOOL)(names < 0 || (names == 0 && listing_compare(first->address, second->address) < 0));
}

/**
 * listing_order() - Put the devices to list into their order.
 * @devices: the devices
 * @count: how many; at most 255
 * @unnamed: devices without a name are listed too
 * @order: where the listed devices' indexes go, in the list's order; room for count
 *
 * Return: how many are listed.
 */
ULONG listing_order(const struct ListingDevice *const *devices, ULONG count, BOOL unnamed, UBYTE *order)
{
    ULONG listed = 0;

    for (ULONG index = 0; index < count; index++)
    {
        if (!listing_shown(devices[index], unnamed))
        {
            continue;
        }

        ULONG place = listed++;

        while (place > 0 && listing_before(devices[index], devices[order[place - 1]]))
        {
            order[place] = order[place - 1];
            place--;
        }
        order[place] = (UBYTE)index;
    }

    return listed;
}
