/* SPDX-License-Identifier: MPL-2.0 */
/*
 * cache.c - the block the HID host keeps with a device's bond: what it
 * must know of the device before it can ask it again, so that a device
 * that reconnects by itself works at once. A BR/EDR device's block is
 * kept under the tag HID_HOST_SERVICE, an LE device's under
 * HID_HOST_LE_SERVICE; the two layouts have their own version numbers.
 *
 * The BR/EDR block, all numbers big-endian:
 *
 *     octet 0      the layout's version, HID_CACHE_VERSION
 *     octet 1      enum HidHostFlag bits: virtual cable, reconnect initiate,
 *                  normally connectable, boot device
 *     octet 2      HIDDeviceSubclass
 *     octet 3      HIDCountryCode
 *     octets 4-5   HIDParserVersion
 *     octets 6-7   the report descriptor's length, n
 *     octets 8...  the report descriptor, n octets, as it is parsed (mended)
 *     the last 4   the Adler-32 checksum of all octets before it
 *
 * The LE block, all numbers big-endian:
 *
 *     octet 0      the layout's version, HID_CACHE_LE_VERSION
 *     octet 1      enum HidHostFlag bits: LE, normally connectable
 *     octet 2      bCountryCode of HID Information
 *     octet 3      the number of Report characteristics, r
 *     octets 4-5   bcdHID of HID Information
 *     octets 6-7   the HID Service's first attribute handle
 *     octets 8-9   its last
 *     octets 10-11 the Report Map's length, n
 *     octets 12... r entries of 7 octets: the value handle, the Client
 *                  Characteristic Configuration handle (0 for none), the
 *                  characteristic properties, the report ID, the report
 *                  type (input or output)
 *     then         the Report Map, n octets, as it is parsed (mended)
 *     the last 4   the Adler-32 checksum of all octets before it
 *
 * A block of another version, another length than its lengths give,
 * another checksum or no descriptor is no block: the device is asked
 * again and the block replaced; so is an LE block with an entry outside
 * its service or of another report type. A layout that changes gets a
 * new version number.
 */

#include <byteorder.h>
#include <types.h>

#include "hid/host_private.h"

#define HID_CACHE_VERSION 1u    /* the BR/EDR layout */
#define HID_CACHE_LE_VERSION 2u /* the LE layout */
#define HID_CACHE_PACKED __attribute__((packed))
#define ADLER_MODULUS 65521u    /* the Adler-32 checksum's modulus */
#define ADLER_SHIFT 16u         /* where its second sum sits */
#define CHECKSUM_SIZE 4u        /* the checksum's octets */

/* The start of a block. */
struct HidCacheHeader
{
    UBYTE  version;          /* HID_CACHE_VERSION */
    UBYTE  flags;            /* enum HidHostFlag */
    UBYTE  subclass;         /* HIDDeviceSubclass */
    UBYTE  country;          /* HIDCountryCode */
    __be16 parserVersion;    /* HIDParserVersion */
    __be16 descriptorLength; /* of the descriptor that follows */
} HID_CACHE_PACKED;

_Static_assert(sizeof(struct HidCacheHeader) + CHECKSUM_SIZE == HID_CACHE_OVERHEAD, "HidCacheHeader");

/* The start of an LE block. */
struct HidCacheLeHeader
{
    UBYTE  version;     /* HID_CACHE_LE_VERSION */
    UBYTE  flags;       /* enum HidHostFlag */
    UBYTE  country;     /* bCountryCode */
    UBYTE  reportCount; /* the entries that follow */
    __be16 hidVersion;  /* bcdHID */
    __be16 first;       /* the HID Service's first attribute handle */
    __be16 last;        /* its last */
    __be16 mapLength;   /* the Report Map's length */
} HID_CACHE_PACKED;

/* One Report characteristic in an LE block. */
struct HidCacheLeEntry
{
    __be16 value;         /* its value's attribute handle */
    __be16 configuration; /* its Client Characteristic Configuration's, 0 for none */
    UBYTE  properties;    /* its characteristic properties */
    UBYTE  id;            /* its report ID */
    UBYTE  kind;          /* its report type: HID_REPORT_INPUT or HID_REPORT_OUTPUT */
} HID_CACHE_PACKED;

_Static_assert(sizeof(struct HidCacheLeHeader) + CHECKSUM_SIZE == HID_CACHE_LE_OVERHEAD, "HidCacheLeHeader");
_Static_assert(sizeof(struct HidCacheLeEntry) == HID_CACHE_LE_ENTRY, "HidCacheLeEntry");

/**
 * cache_checksum() - The Adler-32 checksum of octets.
 * @data: the octets
 * @length: how many
 *
 * Return: the checksum.
 */
static ULONG cache_checksum(const UBYTE *data, ULONG length)
{
    ULONG low = 1;
    ULONG high = 0;

    for (ULONG index = 0; index < length; index++)
    {
        low = (low + data[index]) % ADLER_MODULUS;
        high = (high + low) % ADLER_MODULUS;
    }

    return (high << ADLER_SHIFT) | low;
}

/**
 * cache_stored_checksum() - Read the checksum at the end of a block.
 * @end: the first octet behind the block
 *
 * Return: the checksum the block carries.
 */
static ULONG cache_stored_checksum(const UBYTE *end)
{
    ULONG value = 0;

    for (ULONG index = CHECKSUM_SIZE; index > 0; index--)
    {
        value = (value << HID_OCTET_BITS) | end[-(LONG)index];
    }

    return value;
}

/**
 * hid_cache_start() - Start a block: its header.
 * @block: room for HID_CACHE_OVERHEAD octets and the descriptor
 * @attributes: what the record says of the device
 * @descriptorLength: the descriptor's length, at most HID_HOST_DESCRIPTOR_MAX
 *
 * The caller puts the descriptor where this returns, and then calls
 * hid_cache_finish().
 *
 * Return: where the descriptor goes.
 */
UBYTE *hid_cache_start(UBYTE *block, const struct HidAttributes *attributes, ULONG descriptorLength)
{
    struct HidCacheHeader *header = (struct HidCacheHeader *)block;

    header->version = HID_CACHE_VERSION;
    header->flags = attributes->flags;
    header->subclass = attributes->subclass;
    header->country = attributes->country;
    header->parserVersion = be16(attributes->parserVersion);
    header->descriptorLength = be16((UWORD)descriptorLength);

    return block + sizeof(*header);
}

/**
 * cache_seal() - End a block: its checksum behind its octets.
 * @block: the block
 * @length: its length before the checksum
 *
 * Return: the block's length in octets.
 */
static ULONG cache_seal(UBYTE *block, ULONG length)
{
    ULONG checksum = cache_checksum(block, length);

    for (ULONG index = 0; index < CHECKSUM_SIZE; index++)
    {
        block[length + index] = (UBYTE)(checksum >> ((CHECKSUM_SIZE - 1 - index) * HID_OCTET_BITS));
    }

    return length + CHECKSUM_SIZE;
}

/**
 * cache_sealed() - Whether a block's checksum is right.
 * @block: the block
 * @length: its length with the checksum, at least CHECKSUM_SIZE
 *
 * Return: TRUE when the checksum it carries is that of its octets.
 */
static BOOL cache_sealed(const UBYTE *block, ULONG length)
{
    return (BOOL)(cache_stored_checksum(block + length) == cache_checksum(block, length - CHECKSUM_SIZE));
}

/**
 * hid_cache_finish() - End a block: its checksum.
 * @block: the block, with its header and its descriptor
 * @descriptorLength: the descriptor's length
 *
 * Return: the block's length in octets.
 */
ULONG hid_cache_finish(UBYTE *block, ULONG descriptorLength)
{
    return cache_seal(block, (ULONG)sizeof(struct HidCacheHeader) + descriptorLength);
}

/**
 * hid_cache_read() - Read a block.
 * @block: the block, as it was kept
 * @length: its length in octets
 * @attributes: where what it says of the device goes
 * @descriptor: where the descriptor's place in the block goes
 * @descriptorLength: where its length goes
 *
 * Return: FALSE for a block of another version, without a descriptor, of a length that does not fit its
 * descriptor, or damaged.
 */
BOOL hid_cache_read(const UBYTE *block, ULONG length, struct HidAttributes *attributes, const UBYTE **descriptor,
                    ULONG *descriptorLength)
{
    const struct HidCacheHeader *header = (const struct HidCacheHeader *)block;

    if (length < HID_CACHE_OVERHEAD || header->version != HID_CACHE_VERSION)
    {
        return FALSE;
    }
    *descriptorLength = be16(header->descriptorLength);
    if (*descriptorLength == 0 || length != HID_CACHE_OVERHEAD + *descriptorLength || !cache_sealed(block, length))
    {
        return FALSE;
    }
    attributes->flags = header->flags;
    attributes->subclass = header->subclass;
    attributes->country = header->country;
    attributes->parserVersion = be16(header->parserVersion);
    *descriptor = block + sizeof(*header);

    return TRUE;
}

/**
 * hid_cache_le_start() - Start an LE block: its header and its Report characteristics.
 * @block: room for the block: HID_CACHE_LE_OVERHEAD, an entry a report, and the Report Map
 * @attributes: what HID Information says of the device
 * @gatt: its HID Service, with its reports
 * @mapLength: the Report Map's length
 *
 * The caller puts the Report Map where this returns, and then calls
 * hid_cache_le_finish().
 *
 * Return: where the Report Map goes.
 */
UBYTE *hid_cache_le_start(UBYTE *block, const struct HidAttributes *attributes, const struct HidGatt *gatt,
                          ULONG mapLength)
{
    struct HidCacheLeHeader *header = (struct HidCacheLeHeader *)block;
    struct HidCacheLeEntry *entries = (struct HidCacheLeEntry *)(header + 1);

    header->version = HID_CACHE_LE_VERSION;
    header->flags = attributes->flags;
    header->country = attributes->country;
    header->reportCount = gatt->reportCount;
    header->hidVersion = be16(attributes->parserVersion);
    header->first = be16(gatt->first);
    header->last = be16(gatt->last);
    header->mapLength = be16((UWORD)mapLength);
    for (ULONG index = 0; index < gatt->reportCount; index++)
    {
        const struct HidGattReport *report = &gatt->reports[index];

        entries[index].value = be16(report->value);
        entries[index].configuration = be16(report->configuration);
        entries[index].properties = report->properties;
        entries[index].id = report->id;
        entries[index].kind = report->kind;
    }

    return (UBYTE *)(entries + gatt->reportCount);
}

/**
 * hid_cache_le_finish() - End an LE block: its checksum.
 * @block: the block, with its header, its entries and its Report Map
 * @gatt: the HID Service it was started with
 * @mapLength: the Report Map's length
 *
 * Return: the block's length in octets.
 */
ULONG hid_cache_le_finish(UBYTE *block, const struct HidGatt *gatt, ULONG mapLength)
{
    return cache_seal(block, (ULONG)sizeof(struct HidCacheLeHeader) + gatt->reportCount * HID_CACHE_LE_ENTRY +
                                 mapLength);
}

/**
 * cache_le_handle() - Whether a handle of an LE block lies in its service, after the service's declaration.
 * @handle: the handle
 * @gatt: the service
 *
 * Return: TRUE when it does.
 */
static BOOL cache_le_handle(UWORD handle, const struct HidGatt *gatt)
{
    return (BOOL)(handle > gatt->first && handle <= gatt->last);
}

/**
 * cache_le_entries() - Read the Report characteristics of an LE block.
 * @entries: the block's entries
 * @gatt: the service, its handles and its report count read; the reports go here
 *
 * Return: FALSE for an entry outside the service, or of a report type the host does not keep.
 */
static BOOL cache_le_entries(const struct HidCacheLeEntry *entries, struct HidGatt *gatt)
{
    for (ULONG index = 0; index < gatt->reportCount; index++)
    {
        struct HidGattReport *report = &gatt->reports[index];

        report->value = be16(entries[index].value);
        report->configuration = be16(entries[index].configuration);
        report->properties = entries[index].properties;
        report->id = entries[index].id;
        report->kind = entries[index].kind;
        if (!cache_le_handle(report->value, gatt) ||
            (report->configuration != 0 && !cache_le_handle(report->configuration, gatt)) ||
            (report->kind != HID_REPORT_INPUT && report->kind != HID_REPORT_OUTPUT))
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * hid_cache_le_read() - Read an LE block.
 * @block: the block, as it was kept
 * @length: its length in octets
 * @attributes: where what it says of the device goes
 * @gatt: where its HID Service and its reports go
 * @map: where the Report Map's place in the block goes
 * @mapLength: where its length goes
 *
 * Return: FALSE for a block of another version, without a Report Map, of a length that does not fit its
 * lengths, damaged, or with an entry that cannot be right.
 */
BOOL hid_cache_le_read(const UBYTE *block, ULONG length, struct HidAttributes *attributes, struct HidGatt *gatt,
                       const UBYTE **map, ULONG *mapLength)
{
    const struct HidCacheLeHeader *header = (const struct HidCacheLeHeader *)block;

    if (length < HID_CACHE_LE_OVERHEAD || header->version != HID_CACHE_LE_VERSION ||
        header->reportCount > HID_HOST_LE_REPORTS)
    {
        return FALSE;
    }
    *mapLength = be16(header->mapLength);

    ULONG entries = header->reportCount * HID_CACHE_LE_ENTRY;

    if (*mapLength == 0 || length != HID_CACHE_LE_OVERHEAD + entries + *mapLength || !cache_sealed(block, length))
    {
        return FALSE;
    }
    gatt->first = be16(header->first);
    gatt->last = be16(header->last);
    gatt->reportCount = header->reportCount;
    if (gatt->first == 0 || gatt->last < gatt->first ||
        !cache_le_entries((const struct HidCacheLeEntry *)(header + 1), gatt))
    {
        return FALSE;
    }
    attributes->flags = header->flags;
    attributes->country = header->country;
    attributes->subclass = 0;
    attributes->parserVersion = be16(header->hidVersion);
    *map = block + sizeof(*header) + entries;

    return TRUE;
}
