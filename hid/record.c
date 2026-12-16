/* SPDX-License-Identifier: MPL-2.0 */
/*
 * record.c - reading a device's HID service record (Human Interface
 * Device Profile 1.1.1, 5.3): the answer to a service query is a sequence
 * of attribute lists, one a record, and its shape is the device's to
 * decide.
 *
 * Taken from a record: the first report descriptor of its descriptor
 * list, and the attributes that say how the device connects. An attribute
 * that is missing or of another type than the profile gives has its
 * default: reconnect initiate is then true and the others false, which is
 * the ordinary keyboard or mouse (docs/device-behaviour/hid.md, 1.5). A
 * record without a report descriptor is no HID record.
 */

#include "core/sdp.h"
#include "hid/host_private.h"

#define RECORDS_MAX 8u          /* the records of an answer that are looked at */
#define DESCRIPTOR_REPORT 0x22u /* ClassDescriptorType: a report descriptor */

/* The attributes of a HID service record that are read. */
enum HidRecordAttribute : UWORD
{
    HID_ATTRIBUTE_PARSER_VERSION = 0x0201,       /* HIDParserVersion: 16-bit unsigned */
    HID_ATTRIBUTE_SUBCLASS = 0x0202,             /* HIDDeviceSubclass: 8-bit unsigned */
    HID_ATTRIBUTE_COUNTRY = 0x0203,              /* HIDCountryCode: 8-bit unsigned */
    HID_ATTRIBUTE_VIRTUAL_CABLE = 0x0204,        /* HIDVirtualCable: boolean */
    HID_ATTRIBUTE_RECONNECT_INITIATE = 0x0205,   /* HIDReconnectInitiate: boolean */
    HID_ATTRIBUTE_DESCRIPTOR_LIST = 0x0206,      /* HIDDescriptorList: a sequence of descriptors */
    HID_ATTRIBUTE_NORMALLY_CONNECTABLE = 0x020D, /* HIDNormallyConnectable: boolean */
    HID_ATTRIBUTE_BOOT_DEVICE = 0x020E,          /* HIDBootDevice: boolean */
};

/*
 * A mistake of some old keyboards' descriptors: the key array's Usage
 * Maximum and Logical Maximum of 255 are written with their two octets
 * the wrong way round, which reads as 65280 (hid.md, 1.6).
 */
static const UBYTE swappedMaxima[] = {
    0x05, 0x07,       /* Usage Page (Keyboard/Keypad) */
    0x19, 0x00,       /* Usage Minimum (0) */
    0x2A, 0x00, 0xFF, /* Usage Maximum, two octets: 255 the wrong way round */
    0x15, 0x00,       /* Logical Minimum (0) */
    0x26, 0x00, 0xFF, /* Logical Maximum, two octets: 255 the wrong way round */
};

#define SWAPPED_USAGE_MAXIMUM 5u    /* where the Usage Maximum's two octets are in the run */
#define SWAPPED_LOGICAL_MAXIMUM 10u /* where the Logical Maximum's are */

/**
 * record_flag() - Read a boolean attribute.
 * @record: the record's attributes
 * @attribute: the attribute ID
 * @missing: its value when the record has none, or one that is no boolean
 *
 * Return: the attribute's value.
 */
static BOOL record_flag(const struct Reader *record, UWORD attribute, BOOL missing)
{
    struct SdpElement value;

    if (!sdp_attribute(record, attribute, &value) || value.type != SDP_BOOLEAN || value.length == 0)
    {
        return missing;
    }

    return (BOOL)(sdp_number(&value) != 0);
}

/**
 * record_number() - Read an unsigned attribute of at most 16 bits.
 * @record: the record's attributes
 * @attribute: the attribute ID
 * @missing: its value when the record has none, or one that is no such number
 *
 * Return: the attribute's value.
 */
static UWORD record_number(const struct Reader *record, UWORD attribute, UWORD missing)
{
    struct SdpElement value;

    if (!sdp_attribute(record, attribute, &value) || value.type != SDP_UNSIGNED || value.length > sizeof(UWORD))
    {
        return missing;
    }

    return (UWORD)sdp_number(&value);
}

/**
 * record_attributes() - Read what a record says of its device.
 * @record: the record's attributes
 * @attributes: where it goes
 */
static void record_attributes(const struct Reader *record, struct HidAttributes *attributes)
{
    UBYTE flags = 0;

    if (record_flag(record, HID_ATTRIBUTE_VIRTUAL_CABLE, FALSE))
    {
        flags |= HID_HOST_FLAG_VIRTUAL_CABLE;
    }
    if (record_flag(record, HID_ATTRIBUTE_RECONNECT_INITIATE, TRUE))
    {
        flags |= HID_HOST_FLAG_RECONNECT_INITIATE;
    }
    if (record_flag(record, HID_ATTRIBUTE_NORMALLY_CONNECTABLE, FALSE))
    {
        flags |= HID_HOST_FLAG_NORMALLY_CONNECTABLE;
    }
    if (record_flag(record, HID_ATTRIBUTE_BOOT_DEVICE, FALSE))
    {
        flags |= HID_HOST_FLAG_BOOT_DEVICE;
    }
    attributes->flags = flags;
    attributes->parserVersion = record_number(record, HID_ATTRIBUTE_PARSER_VERSION, HID_PARSER_VERSION_DEFAULT);
    attributes->subclass = (UBYTE)record_number(record, HID_ATTRIBUTE_SUBCLASS, 0);
    attributes->country = (UBYTE)record_number(record, HID_ATTRIBUTE_COUNTRY, 0);
}

/**
 * record_report_descriptor() - Take one entry of a descriptor list when it is a report descriptor.
 * @entry: the entry: a sequence of a descriptor type and the descriptor's octets; more elements are passed over
 * @descriptor: where the descriptor's place goes
 * @length: where its length goes
 *
 * Return: FALSE for an entry of another shape, another type of descriptor, or an empty one.
 */
static BOOL record_report_descriptor(const struct SdpElement *entry, const UBYTE **descriptor, ULONG *length)
{
    struct Reader inside;
    struct SdpElement type;
    struct SdpElement data;

    if (!sdp_enter(entry, &inside) || !sdp_element(&inside, &type) || !sdp_element(&inside, &data))
    {
        return FALSE;
    }
    if (type.type != SDP_UNSIGNED || sdp_number(&type) != DESCRIPTOR_REPORT || data.type != SDP_TEXT ||
        data.length == 0)
    {
        return FALSE;
    }
    *descriptor = data.value;
    *length = data.length;

    return TRUE;
}

/**
 * record_descriptor() - Find the first report descriptor of a record.
 * @record: the record's attributes
 * @descriptor: where the descriptor's place goes
 * @length: where its length goes
 *
 * Return: FALSE when the record has none, or its descriptor list does not hold together.
 */
static BOOL record_descriptor(const struct Reader *record, const UBYTE **descriptor, ULONG *length)
{
    struct SdpElement list;
    struct Reader entries;

    if (!sdp_attribute(record, HID_ATTRIBUTE_DESCRIPTOR_LIST, &list) || !sdp_enter(&list, &entries))
    {
        return FALSE;
    }
    while (reader_left(&entries) > 0)
    {
        struct SdpElement entry;

        if (!sdp_element(&entries, &entry))
        {
            return FALSE;
        }
        if (record_report_descriptor(&entry, descriptor, length))
        {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * hid_record_read() - Read the HID service record out of a service query's answer.
 * @answer: the answer: a sequence of attribute lists
 * @length: its length in octets
 * @attributes: where what the record says of the device goes
 * @descriptor: where the report descriptor's place in the answer goes
 * @descriptorLength: where its length goes
 *
 * The first of the answer's records that has a report descriptor is the
 * one; of its descriptors, the first report descriptor.
 *
 * Return: FALSE when the answer has no such record.
 */
BOOL hid_record_read(const UBYTE *answer, ULONG length, struct HidAttributes *attributes, const UBYTE **descriptor,
                     ULONG *descriptorLength)
{
    struct Reader record;

    for (ULONG index = 0; index < RECORDS_MAX && sdp_record(answer, length, index, &record); index++)
    {
        if (record_descriptor(&record, descriptor, descriptorLength))
        {
            record_attributes(&record, attributes);
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * record_swapped_at() - Whether the run with the swapped maxima starts here.
 * @descriptor: where to look; sizeof(swappedMaxima) octets are there
 *
 * Return: TRUE when it does.
 */
static BOOL record_swapped_at(const UBYTE *descriptor)
{
    for (ULONG index = 0; index < sizeof(swappedMaxima); index++)
    {
        if (descriptor[index] != swappedMaxima[index])
        {
            return FALSE;
        }
    }

    return TRUE;
}

/**
 * hid_record_mend() - Mend the mistakes of descriptors that are known and safe to mend.
 * @descriptor: the descriptor, in memory of the host's own
 * @length: its length in octets
 *
 * One mistake is mended, in any device's descriptor: the key array's
 * maxima of 255 written the wrong way round.
 */
void hid_record_mend(UBYTE *descriptor, ULONG length)
{
    for (ULONG start = 0; start + sizeof(swappedMaxima) <= length; start++)
    {
        if (record_swapped_at(descriptor + start))
        {
            descriptor[start + SWAPPED_USAGE_MAXIMUM] = descriptor[start + SWAPPED_USAGE_MAXIMUM + 1];
            descriptor[start + SWAPPED_USAGE_MAXIMUM + 1] = 0;
            descriptor[start + SWAPPED_LOGICAL_MAXIMUM] = descriptor[start + SWAPPED_LOGICAL_MAXIMUM + 1];
            descriptor[start + SWAPPED_LOGICAL_MAXIMUM + 1] = 0;
        }
    }
}
